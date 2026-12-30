/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v201 qca_cld3_fig_v2.ko-verified wire-parity helpers:
 *   1. Dual-bank TCL_R0_SW_CONFIG_BANK_0 (0x703c NO_CIPHER) & BANK_1
 *      (0x7034 AES_CCMP_128), 40 B htt_tx_msdu_desc_ext2_t, 64 B TCL_DATA
 *      descriptor (dw0..dw6, dw11, dw13, dw15), 32 B WBM2SW_RELEASE parser.
 *   2. WMI_VDEV_INSTALL_KEY (0x5009, WMI_CIPHER_AES_CCM=4, txmic=rxmic=0,
 *      rsc@+0x1c, is_group_key_id_valid@+0x60) & WMI_PEER_SET_PARAM (0x6004,
 *      WMI_PEER_AUTHORIZE id=3, enable=1).
 *   3. 128 B rx_pkt_tlvs + l3_hdr_pad, REO2SW (32 B) & RXDMA_DST (48 B),
 *      ETHERNET_8023 + 802.11 RAW/NATIVE_WIFI + LLC/SNAP decap, and
 *      leak-free RXDMA_BUF0/1/2 replenishment (even on dropped frames).
 *   4. WMI_PEER_ASSOC_COMPLETE (0x6005, Fig BE HE/EHT/MLO/Links/T2LM TLVs)
 *      & WMI_MGMT_TX_SEND (0x7008, dma_iova + inline buf_len=min(len,64)).
 *   5. Hardened WPA2-PSK M3 RSN IE / Key RSC / GTK index 1..3 validation &
 *      EAPOL M4 KI_SECURE detection.
 *
 * Pure inline helpers only (<stdbool.h>, <stddef.h>, <stdint.h>): zero MMIO,
 * zero sleep, zero libc/memcpy/memset, zero float/SIMD, zero logging, zero
 * fake keys/APs/frames.
 */
#ifndef VENICE_FIG_P201_H
#define VENICE_FIG_P201_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- Log format (<= 148 B, zero key/SSID/PSK bytes) ---- */
#define VENICE_P201_DPTX_FMT \
	"VENICE-WIFI6-DPTX: st=%s r=%u m=0x%x/0x%x b=0x%x/0x%x iova=0x%x\n"
#define VENICE_P201_KEY_AUTH_FMT \
	"VENICE-WIFI6-KEY: st=%s ix=%u ci=%u fl=0x%x rc=%d ms=%u\n"

/* ---- SRNG / Bank / RBM constants (qca_cld3_fig_v2.ko) ---- */
#define VENICE_P201_TCL_BANK0_REG            0x00a44074u
#define VENICE_P201_TCL_BANK1_REG            0x00a44078u
#define VENICE_P201_TCL_BANK_STRIDE          0x00000004u
#define VENICE_P201_TCL_DATA_START_RING_ID   0x18u
#define VENICE_P201_TCL_DATA_DESC_BYTES      64u
#define VENICE_P201_WBM2SW_REL_DESC_BYTES    32u
#define VENICE_P201_REO2SW_DST_DESC_BYTES    32u
#define VENICE_P201_RXDMA_DST_DESC_BYTES     48u
#define VENICE_P201_HTT_TX_EXT2_BYTES        40u
#define VENICE_P201_WBM_RBM_SW0_TX0          5u
#define VENICE_P201_WBM_RBM_SW1_RX           6u

#define VENICE_P201_HAL_ENCAP_ETHERNET_8023  2u
#define VENICE_P201_HAL_ENCRYPT_AES_CCMP_128 6u
#define VENICE_P201_HAL_ENCRYPT_NO_CIPHER    7u

#define VENICE_P201_TCL_BANK_OPEN_EAPOL      0u
#define VENICE_P201_TCL_BANK_WPA2_CCMP       1u
#define VENICE_P201_TCL_BANK0_VAL            0x0000703cu
#define VENICE_P201_TCL_BANK1_VAL            0x00007034u

#define VENICE_P201_WBM_SRC_TQM              0u
#define VENICE_P201_WBM_SRC_FW               3u
#define VENICE_P201_WBM_SRC_TCL              5u
#define VENICE_P201_WBM_STATUS_OK            0u

#define VENICE_P201_RX_PKT_TLVS_BYTES        128u
#define VENICE_P201_DECAP_RAW                0u
#define VENICE_P201_DECAP_NATIVE_WIFI        1u
#define VENICE_P201_DECAP_ETHERNET_8023      2u
#define VENICE_P201_REO_PUSH_ERR_DETECTED    0u

#define VENICE_P201_ETH_MIN                  14u
#define VENICE_P201_ETH_MAX                  1514u
#define VENICE_P201_ETH_IPV4                 0x0800u
#define VENICE_P201_ETH_ARP                  0x0806u
#define VENICE_P201_ETH_IPV6                 0x86ddu
#define VENICE_P201_ETH_EAPOL                0x888eu

/* ---- WMI command IDs / TLV tags / crypto constants ---- */
#define VENICE_P201_WMI_CMD_VDEV_INSTALL_KEY 0x5009u
#define VENICE_P201_WMI_CMD_PEER_SET_PARAM   0x6004u
#define VENICE_P201_WMI_CMD_PEER_ASSOC       0x6005u
#define VENICE_P201_WMI_CMD_MGMT_TX_SEND     0x7008u

#define VENICE_P201_WMI_TAG_ARRAY_BYTE       0x0011u
#define VENICE_P201_WMI_TAG_ARRAY_STRUCT     0x0012u
#define VENICE_P201_WMI_TAG_INSTALL_KEY_FP   0x0060u
#define VENICE_P201_WMI_TAG_PEER_SET_PARAM_FP 0x0064u
#define VENICE_P201_WMI_TAG_PEER_ASSOC_FP    0x0065u
#define VENICE_P201_WMI_TAG_VHT_RATE_SET     0x0066u
#define VENICE_P201_WMI_TAG_MGMT_TX_FP       0x01a6u
#define VENICE_P201_WMI_TAG_MGMT_TX_SEND_PRM 0x0284u
#define VENICE_P201_WMI_TAG_PEER_ASSOC_MLO   0x03d0u

#define VENICE_P201_WMI_KEY_FLAG_PAIRWISE    0x00000001u
#define VENICE_P201_WMI_KEY_FLAG_GROUP       0x00000002u
#define VENICE_P201_WMI_CIPHER_AES_CCM       4u /* NOT 5 (WAPI)! */
#define VENICE_P201_WMI_PEER_PARAM_AUTHORIZE 3u
#define VENICE_P201_WMI_PEER_FLAG_HT         0x00001000u
#define VENICE_P201_CCMP128_KEY_LEN          16u
#define VENICE_P201_MGMT_TX_BOUNCE_OFF       0x03c00u /* 512 B free gap before RXBUFS0@0x04000 */
#define VENICE_P201_MGMT_TX_BOUNCE_MAX       512u

#define VENICE_P201_DP_OFF_HP_BUF0           0x00000u
#define VENICE_P201_DP_OFF_HP_BUF1           0x00100u
#define VENICE_P201_DP_OFF_HP_BUF2           0x00180u
#define VENICE_P201_DP_OFF_RXDMA_BUF0        0x01000u
#define VENICE_P201_DP_OFF_RXDMA_BUF1        0x01400u
#define VENICE_P201_DP_OFF_RXDMA_BUF2        0x01800u
#define VENICE_P201_DP_OFF_RXBUFS0           0x04000u
#define VENICE_P201_DP_OFF_RXBUFS1           0x14000u
#define VENICE_P201_DP_OFF_RXBUFS2           0x24000u

/* ---- Pure freestanding memory & endian helpers ---- */
static inline void
venice_p201_zero(void *dst, uint32_t n)
{
	uint8_t *p = (uint8_t *)dst;
	for (uint32_t i = 0u; i < n; i++) p[i] = 0u;
}

static inline void
venice_p201_wipe(void *dst, uint32_t n)
{
	volatile uint8_t *p = (volatile uint8_t *)dst;
	for (uint32_t i = 0u; i < n; i++) p[i] = 0u;
}

static inline void
venice_p201_copy(void *dst, const void *src, uint32_t n)
{
	uint8_t *d = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	for (uint32_t i = 0u; i < n; i++) d[i] = s[i];
}

static inline bool
venice_p201_ct_eq(const uint8_t *a, const uint8_t *b, uint32_t n)
{
	uint8_t diff = 0u;
	for (uint32_t i = 0u; i < n; i++) diff |= (uint8_t)(a[i] ^ b[i]);
	return diff == 0u;
}

static inline uint16_t
venice_p201_r16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint16_t
venice_p201_r16_be(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t
venice_p201_r32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void
venice_p201_w32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline uint64_t
venice_p201_r64_le(const uint8_t *p)
{
	return (uint64_t)venice_p201_r32_le(p) |
	    ((uint64_t)venice_p201_r32_le(p + 4u) << 32);
}

static inline uint16_t
venice_p201_align4(uint16_t n)
{
	return (uint16_t)((n + 3u) & ~3u);
}

/* ---- 1. TCL dual-bank register encoding & 64 B tcl_data_cmd ---- */
static inline uint32_t
venice_p201_tcl_bank_reg_addr(uint8_t bank_id)
{
	return VENICE_P201_TCL_BANK0_REG +
	    ((uint32_t)(bank_id & 0x3fu) * VENICE_P201_TCL_BANK_STRIDE);
}

static inline uint32_t
venice_p201_tcl_encode_bank_reg(bool epd, uint8_t encap_type, uint8_t encrypt_type,
    bool index_lookup_en, bool addrx_en, bool addry_en, uint8_t dscp_tid_map_id)
{
	uint32_t v = 0u;
	if (epd) v |= (1u << 0);
	v |= ((uint32_t)(encap_type & 0x3u) << 1);
	v |= ((uint32_t)(encrypt_type & 0xfu) << 3);
	if (index_lookup_en) v |= (1u << 12);
	if (addrx_en)        v |= (1u << 13);
	if (addry_en)        v |= (1u << 14);
	v |= ((uint32_t)(dscp_tid_map_id & 0x3fu) << 17);
	return v;
}

static inline uint32_t
venice_p201_tcl_bank_open_or_eapol(void)
{
	return venice_p201_tcl_encode_bank_reg(false,
	    VENICE_P201_HAL_ENCAP_ETHERNET_8023,
	    VENICE_P201_HAL_ENCRYPT_NO_CIPHER,
	    true, true, true, 0u);
}

static inline uint32_t
venice_p201_tcl_bank_wpa2_ccmp128(void)
{
	return venice_p201_tcl_encode_bank_reg(false,
	    VENICE_P201_HAL_ENCAP_ETHERNET_8023,
	    VENICE_P201_HAL_ENCRYPT_AES_CCMP_128,
	    true, true, true, 0u);
}

static inline void
venice_p201_htt_build_tx_ext2_unencrypted(uint8_t out40[VENICE_P201_HTT_TX_EXT2_BYTES])
{
	venice_p201_zero(out40, VENICE_P201_HTT_TX_EXT2_BYTES);
	venice_p201_w32_le(out40 + 0x00u, (1u << 8));  /* valid_encrypt_type, encrypt_type=0 */
	venice_p201_w32_le(out40 + 0x14u, (1u << 14)); /* host_tx_desc_pool -> SW0_BM (rbm=5) */
}

struct venice_p201_tcl_data_cfg {
	uint64_t buf_iova;
	uint32_t sw_cookie;
	uint8_t  rbm_id;
	uint8_t  desc_type;
	uint8_t  bank_id;
	uint8_t  lmac_id;
	uint16_t data_length;
	bool     to_fw;
	uint8_t  pkt_offset;
	uint8_t  hlos_tid;
	bool     tid_overwrite;
	uint8_t  dscp_tid_tbl;
	uint16_t tcl_cmd_number;
	uint8_t  vdev_id;
	uint16_t ast_hash;
	bool     addr_search_en;
	uint8_t  search_type;
	bool     csum_offload;
	uint16_t tcl_metadata;
	uint8_t  tcl_ring_idx;
	uint8_t  loop_cnt;
};

static inline bool
venice_p201_tcl_build_data_cmd(uint8_t out64[VENICE_P201_TCL_DATA_DESC_BYTES],
    const struct venice_p201_tcl_data_cfg *c)
{
	if (!out64 || !c) return false;
	if (c->data_length == 0u || c->data_length > 0x3fffu) return false;
	if (c->pkt_offset > 0x7fu || (uint16_t)c->pkt_offset >= c->data_length) return false;
	if ((c->buf_iova >> 40) != 0ULL || (c->sw_cookie >> 20) != 0u) return false;
	if (c->tcl_ring_idx >= 7u) return false;

	venice_p201_zero(out64, VENICE_P201_TCL_DATA_DESC_BYTES);
	uint32_t dw0 = (uint32_t)(c->buf_iova & 0xffffffffULL);
	uint32_t dw1 = (uint32_t)((c->buf_iova >> 32) & 0xffULL) |
	    (((uint32_t)c->rbm_id & 0xfu) << 8) |
	    ((c->sw_cookie & 0xfffffu) << 12);
	uint32_t dw2 = ((uint32_t)c->desc_type & 0x1u) |
	    (((uint32_t)c->bank_id & 0x3fu) << 1) |
	    (((uint32_t)c->lmac_id & 0x3u) << 7) |
	    (((uint32_t)c->data_length & 0x3fffu) << 15) |
	    ((c->to_fw ? 1u : 0u) << 29);
	uint32_t dw3 = (((uint32_t)c->pkt_offset & 0x7fu) << 25);
	uint32_t dw4 = (((uint32_t)c->hlos_tid & 0xfu) << 16) |
	    ((c->tid_overwrite ? 1u : 0u) << 20) |
	    (((uint32_t)c->dscp_tid_tbl & 0x3fu) << 21);
	uint32_t dw5 = ((uint32_t)c->tcl_cmd_number << 16);
	uint32_t dw6 = ((uint32_t)c->vdev_id & 0xffu) |
	    (((uint32_t)c->ast_hash & 0xffffu) << 8) |
	    (c->addr_search_en ? (1u << 24) : 0u) |
	    (((uint32_t)c->search_type & 0x3u) << 25);
	uint32_t dw11 = c->csum_offload ? 0xc0000000u : 0u;
	uint32_t dw13 = (uint32_t)c->tcl_metadata;
	uint8_t ring_id = (uint8_t)(VENICE_P201_TCL_DATA_START_RING_ID + c->tcl_ring_idx);
	uint32_t dw15 = ((uint32_t)ring_id << 20) | (((uint32_t)c->loop_cnt & 0xfu) << 28);

	venice_p201_w32_le(out64 + 0x00u, dw0);
	venice_p201_w32_le(out64 + 0x04u, dw1);
	venice_p201_w32_le(out64 + 0x08u, dw2);
	venice_p201_w32_le(out64 + 0x0cu, dw3);
	venice_p201_w32_le(out64 + 0x10u, dw4);
	venice_p201_w32_le(out64 + 0x14u, dw5);
	venice_p201_w32_le(out64 + 0x18u, dw6);
	venice_p201_w32_le(out64 + 0x2cu, dw11);
	venice_p201_w32_le(out64 + 0x34u, dw13);
	venice_p201_w32_le(out64 + 0x3cu, dw15);
	return true;
}

static inline bool
venice_p201_tcl_parse_data_cmd(const uint8_t in64[VENICE_P201_TCL_DATA_DESC_BYTES],
    struct venice_p201_tcl_data_cfg *out)
{
	if (!in64 || !out) return false;
	venice_p201_zero(out, (uint32_t)sizeof(*out));
	uint32_t dw0  = venice_p201_r32_le(in64 + 0x00u);
	uint32_t dw1  = venice_p201_r32_le(in64 + 0x04u);
	uint32_t dw2  = venice_p201_r32_le(in64 + 0x08u);
	uint32_t dw3  = venice_p201_r32_le(in64 + 0x0cu);
	uint32_t dw4  = venice_p201_r32_le(in64 + 0x10u);
	uint32_t dw5  = venice_p201_r32_le(in64 + 0x14u);
	uint32_t dw6  = venice_p201_r32_le(in64 + 0x18u);
	uint32_t dw11 = venice_p201_r32_le(in64 + 0x2cu);
	uint32_t dw13 = venice_p201_r32_le(in64 + 0x34u);
	uint32_t dw15 = venice_p201_r32_le(in64 + 0x3cu);

	out->buf_iova       = (uint64_t)dw0 | (((uint64_t)(dw1 & 0xffu)) << 32);
	out->rbm_id         = (uint8_t)((dw1 >> 8) & 0xfu);
	out->sw_cookie      = (dw1 >> 12) & 0xfffffu;
	out->desc_type      = (uint8_t)(dw2 & 0x1u);
	out->bank_id        = (uint8_t)((dw2 >> 1) & 0x3fu);
	out->lmac_id        = (uint8_t)((dw2 >> 7) & 0x3u);
	out->data_length    = (uint16_t)((dw2 >> 15) & 0x3fffu);
	out->to_fw          = ((dw2 >> 29) & 0x1u) != 0u;
	out->pkt_offset     = (uint8_t)((dw3 >> 25) & 0x7fu);
	out->hlos_tid       = (uint8_t)((dw4 >> 16) & 0xfu);
	out->tid_overwrite  = ((dw4 >> 20) & 0x1u) != 0u;
	out->dscp_tid_tbl   = (uint8_t)((dw4 >> 21) & 0x3fu);
	out->tcl_cmd_number = (uint16_t)((dw5 >> 16) & 0xffffu);
	out->vdev_id        = (uint8_t)(dw6 & 0xffu);
	out->ast_hash       = (uint16_t)((dw6 >> 8) & 0xffffu);
	out->addr_search_en = ((dw6 >> 24) & 0x1u) != 0u;
	out->search_type    = (uint8_t)((dw6 >> 25) & 0x3u);
	out->csum_offload   = ((dw11 >> 30) & 0x3u) == 0x3u;
	out->tcl_metadata   = (uint16_t)(dw13 & 0xffffu);
	uint8_t ring_id     = (uint8_t)((dw15 >> 20) & 0xffu);
	out->loop_cnt       = (uint8_t)((dw15 >> 28) & 0xfu);
	if (ring_id < VENICE_P201_TCL_DATA_START_RING_ID ||
	    ring_id >= VENICE_P201_TCL_DATA_START_RING_ID + 7u) {
		return false;
	}
	out->tcl_ring_idx = (uint8_t)(ring_id - VENICE_P201_TCL_DATA_START_RING_ID);
	return out->data_length != 0u;
}

struct venice_p201_wbm_rel_info {
	bool     valid;
	uint64_t buf_iova;
	uint8_t  rbm_id;
	uint32_t sw_cookie;
	uint8_t  rel_src;
	uint8_t  tx_status;
	bool     sw_va_mode;
	uint8_t  ring_id;
	uint8_t  loop_cnt;
};

static inline bool
venice_p201_wbm_parse_release(const uint8_t in32[VENICE_P201_WBM2SW_REL_DESC_BYTES],
    struct venice_p201_wbm_rel_info *out)
{
	if (!in32 || !out) return false;
	venice_p201_zero(out, (uint32_t)sizeof(*out));
	uint32_t dw0 = venice_p201_r32_le(in32 + 0x00u);
	uint32_t dw1 = venice_p201_r32_le(in32 + 0x04u);
	uint32_t dw2 = venice_p201_r32_le(in32 + 0x08u);
	uint32_t dw7 = venice_p201_r32_le(in32 + 0x1cu);
	if (dw0 == 0u && dw1 == 0u && dw7 == 0u) return false;

	out->buf_iova   = (uint64_t)dw0 | (((uint64_t)(dw1 & 0xffu)) << 32);
	out->rbm_id     = (uint8_t)((dw1 >> 8) & 0xfu);
	out->sw_cookie  = (dw1 >> 12) & 0xfffffu;
	out->rel_src    = (uint8_t)(dw2 & 0x7u);
	out->tx_status  = (uint8_t)((dw2 >> 13) & 0xfu);
	out->sw_va_mode = ((dw2 >> 30) & 0x1u) != 0u;
	out->ring_id    = (uint8_t)((dw7 >> 20) & 0xffu);
	out->loop_cnt   = (uint8_t)((dw7 >> 28) & 0xfu);
	if (out->sw_va_mode) return false;
	out->valid = true;
	return true;
}

/* Fill TX DMA slot (with 40 B ext2 prefix for EAPOL to_fw=1) and build exact 64 B TCL_DATA desc. */
static inline bool
venice_p201_tx_prepare_slot(uint8_t *slot_va, uint64_t slot_iova,
    uint8_t desc64[VENICE_P201_TCL_DATA_DESC_BYTES],
    const uint8_t *eth, uint32_t eth_len, uint32_t cookie,
    uint8_t vdev_id, uint8_t lmac_id, bool ptk_installed,
    uint16_t cmd_seq, uint8_t loop_cnt, uint32_t *out_flush_len)
{
	if (!slot_va || !desc64 || !eth || eth_len < VENICE_P201_ETH_MIN ||
	    eth_len > VENICE_P201_ETH_MAX || (cookie >> 20) != 0u) {
		return false;
	}
	uint16_t et = venice_p201_r16_be(eth + 12u);
	bool is_eapol = (et == VENICE_P201_ETH_EAPOL);
	if (!is_eapol && et != VENICE_P201_ETH_IPV4 && et != VENICE_P201_ETH_ARP &&
	    et != VENICE_P201_ETH_IPV6) {
		return false;
	}
	struct venice_p201_tcl_data_cfg cfg;
	venice_p201_zero(&cfg, (uint32_t)sizeof(cfg));
	cfg.buf_iova       = slot_iova;
	cfg.sw_cookie      = cookie;
	cfg.rbm_id         = VENICE_P201_WBM_RBM_SW0_TX0;
	cfg.desc_type      = 0u;
	cfg.lmac_id        = lmac_id;
	cfg.tcl_cmd_number = cmd_seq;
	cfg.vdev_id        = vdev_id;
	cfg.addr_search_en = true;
	cfg.tcl_metadata   = (uint16_t)vdev_id;
	cfg.tcl_ring_idx   = 0u;
	cfg.loop_cnt       = (uint8_t)(loop_cnt & 0xfu);
	if (is_eapol) {
		venice_p201_htt_build_tx_ext2_unencrypted(slot_va);
		venice_p201_copy(slot_va + VENICE_P201_HTT_TX_EXT2_BYTES, eth, eth_len);
		cfg.bank_id       = VENICE_P201_TCL_BANK_OPEN_EAPOL; /* 0x703c NO_CIPHER */
		cfg.to_fw         = true;
		cfg.pkt_offset    = VENICE_P201_HTT_TX_EXT2_BYTES;
		cfg.data_length   = (uint16_t)(eth_len + VENICE_P201_HTT_TX_EXT2_BYTES);
		cfg.hlos_tid      = 7u;
		cfg.tid_overwrite = true;
	} else {
		venice_p201_copy(slot_va, eth, eth_len);
		cfg.bank_id       = ptk_installed ? VENICE_P201_TCL_BANK_WPA2_CCMP
		                                  : VENICE_P201_TCL_BANK_OPEN_EAPOL;
		cfg.to_fw         = false;
		cfg.pkt_offset    = 0u;
		cfg.data_length   = (uint16_t)eth_len;
	}
	if (!venice_p201_tcl_build_data_cmd(desc64, &cfg)) {
		return false;
	}
	if (out_flush_len) *out_flush_len = (uint32_t)cfg.data_length;
	return true;
}

static inline bool
venice_p201_is_eapol_m4_frame(const uint8_t *eth, uint32_t len)
{
	if (!eth || len < 113u || eth[12] != 0x88u || eth[13] != 0x8eu) {
		return false;
	}
	uint16_t kinfo = venice_p201_r16_be(eth + 19u);
	/* EAPOL M4: MIC(0x0100) | SECURE(0x0200), no ACK(0x0080) */
	return (kinfo & 0x0380u) == 0x0300u;
}

/* ---- 2. RX 128 B rx_pkt_tlvs + l3_hdr_pad + REO2SW + 802.11 decap + leak-free recycle ---- */
static inline uint8_t
venice_p201_rx_tlv_l3_pad(const uint8_t tlvs[VENICE_P201_RX_PKT_TLVS_BYTES])
{
	return (uint8_t)((venice_p201_r32_le(tlvs + 0x10u) >> 26) & 0x3u);
}

static inline uint8_t
venice_p201_rx_tlv_decap_fmt(const uint8_t tlvs[VENICE_P201_RX_PKT_TLVS_BYTES])
{
	return (uint8_t)((venice_p201_r32_le(tlvs + 0x2cu) >> 8) & 0x3u);
}

static inline bool
venice_p201_rx_tlv_msdu_done(const uint8_t tlvs[VENICE_P201_RX_PKT_TLVS_BYTES])
{
	return ((venice_p201_r32_le(tlvs + 0x44u) >> 31) & 0x1u) != 0u;
}

static inline uint16_t
venice_p201_rx_tlv_msdu_len(const uint8_t tlvs[VENICE_P201_RX_PKT_TLVS_BYTES])
{
	return (uint16_t)(venice_p201_r32_le(tlvs + 0x28u) & 0x3fffu);
}

static inline void
venice_p201_rx_build_pkt_tlvs(uint8_t tlvs[VENICE_P201_RX_PKT_TLVS_BYTES],
    uint8_t decap_fmt, uint8_t l3_hdr_pad, uint16_t msdu_len, bool msdu_done)
{
	venice_p201_zero(tlvs, VENICE_P201_RX_PKT_TLVS_BYTES);
	venice_p201_w32_le(tlvs + 0x10u, ((uint32_t)(l3_hdr_pad & 0x3u) << 26));
	venice_p201_w32_le(tlvs + 0x28u, (uint32_t)(msdu_len & 0x3fffu));
	venice_p201_w32_le(tlvs + 0x2cu, ((uint32_t)(decap_fmt & 0x3u) << 8));
	venice_p201_w32_le(tlvs + 0x44u, msdu_done ? (1u << 31) : 0u);
}

struct venice_p201_reo_dest_info {
	bool     valid;
	uint64_t buf_iova;
	uint8_t  rbm;
	uint8_t  ring_idx;
	uint8_t  mac_id;
	uint32_t cookie;
	uint32_t cookie_slot;
	bool     fragment_flag;
	bool     bar_frame;
	bool     first_msdu;
	bool     last_msdu;
	bool     msdu_continuation;
	uint16_t msdu_len;
	bool     cookie_conv_err;
	uint8_t  buf_type;
	uint8_t  push_reason;
	uint8_t  error_code;
	uint8_t  reo_ring_id;
	uint8_t  loop_cnt;
};

static inline void
venice_p201_build_reo_dest(uint8_t out32[VENICE_P201_REO2SW_DST_DESC_BYTES],
    uint64_t biova, uint8_t rbm, uint32_t cookie, uint16_t msdu_len,
    bool first_msdu, bool last_msdu, bool cont, bool frag,
    uint8_t push_reason, uint8_t err_code, uint8_t reo_ring_id, uint8_t loop_cnt)
{
	venice_p201_zero(out32, VENICE_P201_REO2SW_DST_DESC_BYTES);
	venice_p201_w32_le(out32 + 0x00u, (uint32_t)(biova & 0xffffffffULL));
	venice_p201_w32_le(out32 + 0x04u, (uint32_t)((biova >> 32) & 0xffULL) |
	    (((uint32_t)rbm & 0xfu) << 8) | ((cookie & 0xfffffu) << 12));
	venice_p201_w32_le(out32 + 0x08u, 1u | (frag ? (1u << 9) : 0u));
	venice_p201_w32_le(out32 + 0x10u, (first_msdu ? 1u : 0u) |
	    (last_msdu ? (1u << 1) : 0u) | (cont ? (1u << 2) : 0u) |
	    (((uint32_t)msdu_len & 0x3fffu) << 3));
	venice_p201_w32_le(out32 + 0x1cu, (((uint32_t)push_reason & 0x3u) << 1) |
	    (((uint32_t)err_code & 0x1fu) << 3) | ((uint32_t)reo_ring_id << 20) |
	    (((uint32_t)loop_cnt & 0xfu) << 28));
}

static inline bool
venice_p201_parse_reo_dest(const uint8_t in32[VENICE_P201_REO2SW_DST_DESC_BYTES],
    uint8_t buf_rings, uint8_t expected_rbm, struct venice_p201_reo_dest_info *out)
{
	if (!in32 || !out || buf_rings == 0u || buf_rings > 3u) return false;
	venice_p201_zero(out, (uint32_t)sizeof(*out));
	uint32_t dw0 = venice_p201_r32_le(in32 + 0x00u);
	uint32_t dw1 = venice_p201_r32_le(in32 + 0x04u);
	uint32_t dw2 = venice_p201_r32_le(in32 + 0x08u);
	uint32_t dw4 = venice_p201_r32_le(in32 + 0x10u);
	uint32_t dw5 = venice_p201_r32_le(in32 + 0x14u);
	uint32_t dw7 = venice_p201_r32_le(in32 + 0x1cu);
	if (dw0 == 0u && dw1 == 0u && dw7 == 0u) return false;

	uint32_t cookie = (dw1 >> 12) & 0xfffffu;
	uint8_t rbm = (uint8_t)((dw1 >> 8) & 0xfu);
	uint8_t ring_idx = (uint8_t)((cookie >> 16) & 0x3u);
	uint32_t slot1 = cookie & 0xffffu;

	out->buf_iova          = (uint64_t)dw0 | (((uint64_t)(dw1 & 0xffu)) << 32);
	out->rbm               = rbm;
	out->ring_idx          = ring_idx;
	out->mac_id            = (buf_rings >= 3u) ? (ring_idx == 2u ? 1u : 0u) : ring_idx;
	out->cookie            = cookie;
	out->cookie_slot       = slot1;
	out->fragment_flag     = ((dw2 >> 9) & 0x1u) != 0u;
	out->bar_frame         = ((dw2 >> 12) & 0x1u) != 0u;
	out->first_msdu        = (dw4 & 0x1u) != 0u;
	out->last_msdu         = ((dw4 >> 1) & 0x1u) != 0u;
	out->msdu_continuation = ((dw4 >> 2) & 0x1u) != 0u;
	out->msdu_len          = (uint16_t)((dw4 >> 3) & 0x3fffu);
	out->cookie_conv_err   = ((dw5 >> 3) & 0x1u) != 0u;
	out->buf_type          = (uint8_t)(dw7 & 0x1u);
	out->push_reason       = (uint8_t)((dw7 >> 1) & 0x3u);
	out->error_code        = (uint8_t)((dw7 >> 3) & 0x1fu);
	out->reo_ring_id       = (uint8_t)((dw7 >> 20) & 0xffu);
	out->loop_cnt          = (uint8_t)((dw7 >> 28) & 0xfu);

	if (out->cookie_conv_err || out->buf_type != 0u) return false;
	if ((cookie >> 18) != 0u || ring_idx >= buf_rings ||
	    rbm != (expected_rbm & 0xfu) || slot1 == 0u || slot1 > 32u) {
		return false;
	}
	out->valid = true;
	return true;
}

static inline int
venice_p201_decap_to_8023(uint8_t decap_fmt, const uint8_t *pkt, uint32_t pkt_len,
    uint8_t *out_eth, uint32_t out_cap, uint32_t *out_eth_len)
{
	if (out_eth_len) *out_eth_len = 0u;
	if (!pkt || !out_eth) return -22;
	if (decap_fmt == VENICE_P201_DECAP_ETHERNET_8023) {
		if (pkt_len < VENICE_P201_ETH_MIN || pkt_len > VENICE_P201_ETH_MAX ||
		    pkt_len > out_cap) {
			return -22;
		}
		venice_p201_copy(out_eth, pkt, pkt_len);
		if (out_eth_len) *out_eth_len = pkt_len;
		return 0;
	}
	if (decap_fmt != VENICE_P201_DECAP_RAW &&
	    decap_fmt != VENICE_P201_DECAP_NATIVE_WIFI) {
		return -22;
	}
	if (pkt_len < 24u + 8u) return -22;
	uint8_t fc0 = pkt[0], fc1 = pkt[1];
	if ((fc0 & 0x0cu) != 0x08u || (fc0 & 0x40u) != 0u) return -22;
	bool to_ds = (fc1 & 0x01u) != 0u;
	bool from_ds = (fc1 & 0x02u) != 0u;
	uint32_t hdr_len = 24u;
	if (to_ds && from_ds) hdr_len += 6u;
	if ((fc0 & 0x80u) != 0u) {
		if (pkt_len < hdr_len + 2u || (pkt[hdr_len] & 0x80u) != 0u) return -22;
		hdr_len += 2u;
		if ((fc1 & 0x80u) != 0u) hdr_len += 4u;
	}
	if ((fc1 & 0x40u) != 0u) {
		if (pkt_len < hdr_len + 8u || (pkt[hdr_len + 3u] & 0x20u) == 0u) return -22;
		hdr_len += 8u;
	}
	if (pkt_len < hdr_len + 8u) return -22;
	const uint8_t *da = NULL, *sa = NULL;
	if (!to_ds && !from_ds)      { da = pkt + 4u;  sa = pkt + 10u; }
	else if (!to_ds && from_ds)  { da = pkt + 4u;  sa = pkt + 16u; }
	else if (to_ds && !from_ds)  { da = pkt + 16u; sa = pkt + 10u; }
	else                         { da = pkt + 16u; sa = pkt + 24u; }
	const uint8_t *llc = pkt + hdr_len;
	if (llc[0] != 0xaau || llc[1] != 0xaau || llc[2] != 0x03u ||
	    llc[3] != 0x00u || llc[4] != 0x00u || (llc[5] != 0x00u && llc[5] != 0xf8u)) {
		return -22;
	}
	uint32_t l3_len = pkt_len - (hdr_len + 8u);
	uint32_t eth_len = 14u + l3_len;
	if (eth_len > VENICE_P201_ETH_MAX || eth_len > out_cap) return -22;
	venice_p201_copy(out_eth + 0u, da, 6u);
	venice_p201_copy(out_eth + 6u, sa, 6u);
	out_eth[12] = llc[6];
	out_eth[13] = llc[7];
	if (l3_len > 0u) venice_p201_copy(out_eth + 14u, llc + 8u, l3_len);
	if (out_eth_len) *out_eth_len = eth_len;
	return 0;
}

static inline bool
venice_p201_ring_offsets(uint8_t ring_idx, uint32_t *ring_off,
    uint32_t *hp_off, uint32_t *bufs_off)
{
	if (ring_idx == 0u) {
		if (ring_off) *ring_off = VENICE_P201_DP_OFF_RXDMA_BUF0;
		if (hp_off)   *hp_off   = VENICE_P201_DP_OFF_HP_BUF0;
		if (bufs_off) *bufs_off = VENICE_P201_DP_OFF_RXBUFS0;
		return true;
	}
	if (ring_idx == 1u) {
		if (ring_off) *ring_off = VENICE_P201_DP_OFF_RXDMA_BUF1;
		if (hp_off)   *hp_off   = VENICE_P201_DP_OFF_HP_BUF1;
		if (bufs_off) *bufs_off = VENICE_P201_DP_OFF_RXBUFS1;
		return true;
	}
	if (ring_idx == 2u) {
		if (ring_off) *ring_off = VENICE_P201_DP_OFF_RXDMA_BUF2;
		if (hp_off)   *hp_off   = VENICE_P201_DP_OFF_HP_BUF2;
		if (bufs_off) *bufs_off = VENICE_P201_DP_OFF_RXBUFS2;
		return true;
	}
	return false;
}

static inline bool
venice_p201_eth_allowed(const uint8_t *eth, uint32_t len, bool allow_eapol)
{
	if (!eth || len < VENICE_P201_ETH_MIN || len > VENICE_P201_ETH_MAX) return false;
	uint16_t et = venice_p201_r16_be(eth + 12u);
	if (et == VENICE_P201_ETH_IPV4 || et == VENICE_P201_ETH_ARP ||
	    et == VENICE_P201_ETH_IPV6) {
		return true;
	}
	return allow_eapol && et == VENICE_P201_ETH_EAPOL;
}

static inline bool
venice_p201_replenish_rx_buf(uint8_t *dma_va, uint32_t dma_sz, uint64_t iova_base,
    uint8_t ring_idx, uint32_t cookie_slot, uint32_t cookie, uint8_t rbm)
{
	if (!dma_va || dma_sz < 0x40000u || cookie_slot == 0u || cookie_slot > 32u) {
		return false;
	}
	uint32_t ring_off = 0u, hp_off = 0u, bufs_off = 0u;
	if (!venice_p201_ring_offsets(ring_idx, &ring_off, &hp_off, &bufs_off)) return false;
	const uint32_t esz_dw = 2u, ring_dw = 128u;
	uint32_t hp_dw = venice_p201_r32_le(dma_va + hp_off);
	if (hp_dw >= ring_dw || (hp_dw % esz_dw) != 0u) return false;
	uint32_t buf_pos = bufs_off + (cookie_slot - 1u) * 2048u;
	if (buf_pos + 2048u > dma_sz) return false;
	uint64_t biova = iova_base + (uint64_t)buf_pos;
	uint8_t *ent = dma_va + ring_off + (hp_dw / esz_dw) * 8u;
	venice_p201_w32_le(ent + 0u, (uint32_t)(biova & 0xffffffffULL));
	venice_p201_w32_le(ent + 4u, (uint32_t)((biova >> 32) & 0xffULL) |
	    (((uint32_t)rbm & 0xfu) << 8) | ((cookie & 0xfffffu) << 12));
	venice_p201_w32_le(dma_va + hp_off, (hp_dw + esz_dw) % ring_dw);
	return true;
}

typedef void (*venice_p201_rx_sink_fn)(void *ctx, uint8_t mac_id, uint8_t ring_idx,
    const uint8_t *eth, uint32_t len);

static inline int
venice_p201_reo_deliver_entry(uint8_t *dma_va, uint32_t dma_sz, uint64_t iova_base,
    uint8_t buf_rings, uint8_t expected_rbm,
    const uint8_t reo_entry[VENICE_P201_REO2SW_DST_DESC_BYTES],
    bool has_rx_pkt_tlvs, bool allow_eapol,
    uint8_t scratch_eth[VENICE_P201_ETH_MAX],
    venice_p201_rx_sink_fn sink, void *sink_ctx,
    uint8_t *out_ring_idx, bool *out_replenished)
{
	if (out_ring_idx) *out_ring_idx = 0xffu;
	if (out_replenished) *out_replenished = false;
	if (!dma_va || dma_sz < 0x40000u || !reo_entry || !scratch_eth) return -22;
	uint32_t dw0 = venice_p201_r32_le(reo_entry + 0x00u);
	uint32_t dw1 = venice_p201_r32_le(reo_entry + 0x04u);
	uint32_t dw7 = venice_p201_r32_le(reo_entry + 0x1cu);
	if (dw0 == 0u && dw1 == 0u && dw7 == 0u) return -11;

	struct venice_p201_reo_dest_info info;
	if (!venice_p201_parse_reo_dest(reo_entry, buf_rings, expected_rbm, &info)) return -22;
	uint32_t ring_off = 0u, hp_off = 0u, bufs_off = 0u;
	if (!venice_p201_ring_offsets(info.ring_idx, &ring_off, &hp_off, &bufs_off)) return -22;
	uint32_t buf_pos = bufs_off + (info.cookie_slot - 1u) * 2048u;
	if (buf_pos + 2048u > dma_sz) return -22;
	const uint8_t *slot_va = dma_va + buf_pos;

	int rc = 0;
	if (info.push_reason == VENICE_P201_REO_PUSH_ERR_DETECTED ||
	    info.error_code != 0u || info.bar_frame) {
		rc = -5;
	} else if (info.msdu_continuation || info.fragment_flag ||
	    !info.first_msdu || !info.last_msdu) {
		rc = -71;
	} else {
		uint32_t pkt_off = 0u;
		uint8_t decap_fmt = VENICE_P201_DECAP_ETHERNET_8023;
		if (has_rx_pkt_tlvs) {
			if (!venice_p201_rx_tlv_msdu_done(slot_va)) {
				rc = -5;
			} else {
				pkt_off = VENICE_P201_RX_PKT_TLVS_BYTES +
				    (uint32_t)venice_p201_rx_tlv_l3_pad(slot_va);
				decap_fmt = venice_p201_rx_tlv_decap_fmt(slot_va);
			}
		}
		if (rc == 0) {
			if (info.msdu_len == 0u || pkt_off + (uint32_t)info.msdu_len > 2048u) {
				rc = -22;
			} else {
				uint32_t eth_len = 0u;
				rc = venice_p201_decap_to_8023(decap_fmt, slot_va + pkt_off,
				    info.msdu_len, scratch_eth, VENICE_P201_ETH_MAX, &eth_len);
				if (rc == 0 && !venice_p201_eth_allowed(scratch_eth, eth_len, allow_eapol)) {
					rc = -22;
				}
				if (rc == 0) {
					if (out_ring_idx) *out_ring_idx = info.ring_idx;
					if (sink) sink(sink_ctx, info.mac_id, info.ring_idx, scratch_eth, eth_len);
				}
			}
		}
	}
	bool rep = venice_p201_replenish_rx_buf(dma_va, dma_sz, iova_base,
	    info.ring_idx, info.cookie_slot, info.cookie, expected_rbm);
	if (out_replenished) *out_replenished = rep;
	if (!rep && rc == 0) return -22;
	return rc;
}

static inline int
venice_p201_rxdma_deliver_entry(uint8_t *dma_va, uint32_t dma_sz, uint64_t iova_base,
    uint8_t buf_rings, uint8_t expected_rbm,
    const uint8_t dst_entry[VENICE_P201_RXDMA_DST_DESC_BYTES],
    bool auto_detect_tlvs, bool force_tlvs, bool allow_eapol,
    uint8_t scratch_eth[VENICE_P201_ETH_MAX],
    venice_p201_rx_sink_fn sink, void *sink_ctx,
    uint8_t *out_ring_idx, bool *out_replenished)
{
	if (out_ring_idx) *out_ring_idx = 0xffu;
	if (out_replenished) *out_replenished = false;
	if (!dma_va || dma_sz < 0x40000u || !dst_entry || !scratch_eth ||
	    buf_rings == 0u || buf_rings > 3u) {
		return -22;
	}
	uint32_t dw0 = venice_p201_r32_le(dst_entry + 0x00u);
	uint32_t dw1 = venice_p201_r32_le(dst_entry + 0x04u);
	uint32_t dw2 = venice_p201_r32_le(dst_entry + 0x08u);
	if (dw0 == 0u && dw1 == 0u) return -11;

	uint32_t cookie = (dw1 >> 12) & 0xfffffu;
	uint8_t rbm = (uint8_t)((dw1 >> 8) & 0xfu);
	uint8_t ring_idx = (uint8_t)((cookie >> 16) & 0x3u);
	uint32_t slot1 = cookie & 0xffffu;
	if ((cookie >> 18) != 0u || ring_idx >= buf_rings ||
	    rbm != (expected_rbm & 0xfu) || slot1 == 0u || slot1 > 32u) {
		return -22;
	}
	uint32_t ring_off = 0u, hp_off = 0u, bufs_off = 0u;
	if (!venice_p201_ring_offsets(ring_idx, &ring_off, &hp_off, &bufs_off)) return -22;
	uint32_t hp_dw = venice_p201_r32_le(dma_va + hp_off);
	if (hp_dw >= 128u || (hp_dw % 2u) != 0u) return -22;
	uint32_t buf_pos = bufs_off + (slot1 - 1u) * 2048u;
	if (buf_pos + 2048u > dma_sz) return -22;
	const uint8_t *slot_va = dma_va + buf_pos;
	uint16_t msdu_len = (uint16_t)(dw2 & 0x3fffu);
	bool has_err = ((dw2 >> 31) & 1u) != 0u;
	uint8_t mac_id = (buf_rings >= 3u) ? (ring_idx == 2u ? 1u : 0u) : ring_idx;

	int rc = 0;
	if (has_err) {
		rc = -5;
	} else {
		bool use_tlvs = force_tlvs ||
		    (auto_detect_tlvs && venice_p201_rx_tlv_msdu_done(slot_va));
		uint32_t pkt_off = 0u;
		uint8_t decap_fmt = VENICE_P201_DECAP_ETHERNET_8023;
		if (use_tlvs) {
			if (!venice_p201_rx_tlv_msdu_done(slot_va)) {
				rc = -5;
			} else {
				pkt_off = VENICE_P201_RX_PKT_TLVS_BYTES +
				    (uint32_t)venice_p201_rx_tlv_l3_pad(slot_va);
				decap_fmt = venice_p201_rx_tlv_decap_fmt(slot_va);
			}
		}
		if (rc == 0) {
			if (msdu_len == 0u || pkt_off + (uint32_t)msdu_len > 2048u) {
				rc = -22;
			} else {
				uint32_t eth_len = 0u;
				rc = venice_p201_decap_to_8023(decap_fmt, slot_va + pkt_off,
				    msdu_len, scratch_eth, VENICE_P201_ETH_MAX, &eth_len);
				if (rc == 0 && !venice_p201_eth_allowed(scratch_eth, eth_len, allow_eapol)) {
					rc = -22;
				}
				if (rc == 0) {
					if (out_ring_idx) *out_ring_idx = ring_idx;
					if (sink) sink(sink_ctx, mac_id, ring_idx, scratch_eth, eth_len);
				}
			}
		}
	}
	bool rep = venice_p201_replenish_rx_buf(dma_va, dma_sz, iova_base,
	    ring_idx, slot1, cookie, expected_rbm);
	if (out_replenished) *out_replenished = rep;
	return rc;
}

/* ---- 3. Exact qca_cld3_fig_v2.ko WMI TLV Packers ---- */
static inline void
venice_p201_wmi_tlv_hdr(uint8_t *p, uint16_t tag, uint16_t len_body)
{
	venice_p201_w32_le(p, ((uint32_t)tag << 16) | (uint32_t)len_body);
}

static inline uint16_t
venice_p201_wmi_wrap_htc(uint8_t *out, uint8_t ep, uint32_t cmd_id, uint16_t tlv_bytes)
{
	uint16_t htc_plen = (uint16_t)(4u + tlv_bytes);
	out[0] = ep; out[1] = 0u;
	out[2] = (uint8_t)(htc_plen & 0xffu);
	out[3] = (uint8_t)((htc_plen >> 8) & 0xffu);
	out[4] = 0u; out[5] = 0u; out[6] = 0u; out[7] = 0u;
	venice_p201_w32_le(out + 8u, cmd_id);
	return (uint16_t)(8u + htc_plen);
}

static inline uint16_t
venice_p201_wmi_pack_install_key_ccmp(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, const uint8_t peer_mac[6], bool is_pairwise,
    uint8_t key_idx, uint32_t extra_key_flags, uint64_t key_rsc_counter,
    const uint8_t key_data[VENICE_P201_CCMP128_KEY_LEN], uint8_t key_len)
{
	const uint16_t fp_body = 0x64u, arr_body = 0x10u;
	const uint16_t tlv_bytes = (uint16_t)((4u + fp_body) + (4u + arr_body));
	const uint16_t tot_bytes = (uint16_t)(12u + tlv_bytes);
	if (!out || !peer_mac || !key_data || out_cap < tot_bytes) return 0u;
	if (key_len != VENICE_P201_CCMP128_KEY_LEN) return 0u;
	if (is_pairwise ? (key_idx != 0u) : (key_idx < 1u || key_idx > 3u)) return 0u;

	venice_p201_zero(out, tot_bytes);
	uint8_t *fp = out + 12u;
	uint32_t kflags = (is_pairwise ? VENICE_P201_WMI_KEY_FLAG_PAIRWISE
	                               : VENICE_P201_WMI_KEY_FLAG_GROUP) | extra_key_flags;
	venice_p201_wmi_tlv_hdr(fp, VENICE_P201_WMI_TAG_INSTALL_KEY_FP, fp_body);
	venice_p201_w32_le(fp + 0x04u, vdev_id);
	venice_p201_w32_le(fp + 0x08u, venice_p201_r32_le(peer_mac));
	venice_p201_w32_le(fp + 0x0cu, (uint32_t)venice_p201_r16_le(peer_mac + 4u));
	venice_p201_w32_le(fp + 0x10u, (uint32_t)key_idx);
	venice_p201_w32_le(fp + 0x14u, kflags);
	venice_p201_w32_le(fp + 0x18u, VENICE_P201_WMI_CIPHER_AES_CCM); /* 4u */
	venice_p201_w32_le(fp + 0x1cu, (uint32_t)(key_rsc_counter & 0xffffffffULL));
	venice_p201_w32_le(fp + 0x20u, (uint32_t)(key_rsc_counter >> 32));
	venice_p201_w32_le(fp + 0x54u, (uint32_t)VENICE_P201_CCMP128_KEY_LEN);
	venice_p201_w32_le(fp + 0x58u, 0u); /* txmic_len = 0 for CCMP-128 */
	venice_p201_w32_le(fp + 0x5cu, 0u); /* rxmic_len = 0 for CCMP-128 */
	venice_p201_w32_le(fp + 0x60u, is_pairwise ? 0u : 1u);
	venice_p201_w32_le(fp + 0x64u, is_pairwise ? 0u : (uint32_t)key_idx);

	uint8_t *arr = fp + 0x68u;
	venice_p201_wmi_tlv_hdr(arr, VENICE_P201_WMI_TAG_ARRAY_BYTE, arr_body);
	venice_p201_copy(arr + 4u, key_data, VENICE_P201_CCMP128_KEY_LEN);
	return venice_p201_wmi_wrap_htc(out, ep, VENICE_P201_WMI_CMD_VDEV_INSTALL_KEY, tlv_bytes);
}

static inline uint16_t
venice_p201_wmi_pack_peer_authorize(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, const uint8_t peer_mac[6], bool authorized)
{
	const uint16_t tlv_bytes = 0x18u, tot_bytes = (uint16_t)(12u + tlv_bytes);
	if (!out || !peer_mac || out_cap < tot_bytes) return 0u;
	venice_p201_zero(out, tot_bytes);
	uint8_t *fp = out + 12u;
	venice_p201_wmi_tlv_hdr(fp, VENICE_P201_WMI_TAG_PEER_SET_PARAM_FP, 0x14u);
	venice_p201_w32_le(fp + 0x04u, vdev_id);
	venice_p201_w32_le(fp + 0x08u, venice_p201_r32_le(peer_mac));
	venice_p201_w32_le(fp + 0x0cu, (uint32_t)venice_p201_r16_le(peer_mac + 4u));
	venice_p201_w32_le(fp + 0x10u, VENICE_P201_WMI_PEER_PARAM_AUTHORIZE);
	venice_p201_w32_le(fp + 0x14u, authorized ? 1u : 0u);
	return venice_p201_wmi_wrap_htc(out, ep, VENICE_P201_WMI_CMD_PEER_SET_PARAM, tlv_bytes);
}

static inline uint16_t
venice_p201_wmi_pack_peer_assoc_fig(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, const uint8_t peer_mac[6], uint16_t assoc_id,
    uint32_t peer_flags, uint16_t peer_caps, uint32_t phymode, uint8_t nss,
    const uint8_t *legacy_rates, uint8_t num_legacy,
    const uint8_t *ht_rates, uint8_t num_ht)
{
	if (!out || !peer_mac || num_legacy > 32u || num_ht > 32u) return 0u;
	if ((num_legacy != 0u && !legacy_rates) || (num_ht != 0u && !ht_rates)) return 0u;
	uint16_t leg_pad = venice_p201_align4(num_legacy);
	uint16_t ht_pad  = venice_p201_align4(num_ht);
	uint16_t tlv_bytes = (uint16_t)(0x17cu + 4u + leg_pad + 4u + ht_pad +
	    0x18u + 4u + 4u + 0x48u + 4u + 4u);
	uint16_t tot_bytes = (uint16_t)(12u + tlv_bytes);
	if (out_cap < tot_bytes) return 0u;

	venice_p201_zero(out, tot_bytes);
	uint8_t *fp = out + 12u;
	venice_p201_wmi_tlv_hdr(fp, VENICE_P201_WMI_TAG_PEER_ASSOC_FP, 0x178u);
	venice_p201_w32_le(fp + 0x04u, venice_p201_r32_le(peer_mac));
	venice_p201_w32_le(fp + 0x08u, (uint32_t)venice_p201_r16_le(peer_mac + 4u));
	venice_p201_w32_le(fp + 0x0cu, vdev_id);
	venice_p201_w32_le(fp + 0x10u, 1u);
	venice_p201_w32_le(fp + 0x14u, (uint32_t)(assoc_id & 0x07ffu));
	venice_p201_w32_le(fp + 0x18u, peer_flags);
	venice_p201_w32_le(fp + 0x1cu, (uint32_t)peer_caps);
	venice_p201_w32_le(fp + 0x20u, 10u);
	venice_p201_w32_le(fp + 0x28u, 3895u);
	venice_p201_w32_le(fp + 0x34u, (uint32_t)(nss != 0u ? nss : 1u));
	venice_p201_w32_le(fp + 0x3cu, phymode);
	venice_p201_w32_le(fp + 0x48u, (uint32_t)num_legacy);
	venice_p201_w32_le(fp + 0x4cu, (uint32_t)num_ht);

	uint8_t *q = fp + 0x17cu;
	venice_p201_wmi_tlv_hdr(q, VENICE_P201_WMI_TAG_ARRAY_BYTE, leg_pad);
	q += 4u;
	if (num_legacy != 0u) venice_p201_copy(q, legacy_rates, num_legacy);
	q += leg_pad;

	venice_p201_wmi_tlv_hdr(q, VENICE_P201_WMI_TAG_ARRAY_BYTE, ht_pad);
	q += 4u;
	if (num_ht != 0u) venice_p201_copy(q, ht_rates, num_ht);
	q += ht_pad;

	venice_p201_wmi_tlv_hdr(q, VENICE_P201_WMI_TAG_VHT_RATE_SET, 0x14u);
	q += 0x18u;
	venice_p201_wmi_tlv_hdr(q, VENICE_P201_WMI_TAG_ARRAY_STRUCT, 0u); /* HE */
	q += 4u;
	venice_p201_wmi_tlv_hdr(q, VENICE_P201_WMI_TAG_ARRAY_STRUCT, 0u); /* EHT */
	q += 4u;
	venice_p201_wmi_tlv_hdr(q, VENICE_P201_WMI_TAG_ARRAY_STRUCT, 0x44u); /* MLO */
	venice_p201_wmi_tlv_hdr(q + 4u, VENICE_P201_WMI_TAG_PEER_ASSOC_MLO, 0x40u);
	q += 0x48u;
	venice_p201_wmi_tlv_hdr(q, VENICE_P201_WMI_TAG_ARRAY_STRUCT, 0u); /* Links */
	q += 4u;
	venice_p201_wmi_tlv_hdr(q, VENICE_P201_WMI_TAG_ARRAY_STRUCT, 0u); /* T2LM */
	return venice_p201_wmi_wrap_htc(out, ep, VENICE_P201_WMI_CMD_PEER_ASSOC, tlv_bytes);
}

static inline uint16_t
venice_p201_wmi_pack_mgmt_tx_fig(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint32_t desc_id, uint32_t chan_freq,
    uint64_t dma_iova, const uint8_t *frame, uint16_t frame_len)
{
	if (!out || !frame || frame_len < 24u || (dma_iova >> 37) != 0ULL) return 0u;
	uint16_t inline_len = (frame_len <= 64u) ? frame_len : 64u;
	uint16_t inline_pad = venice_p201_align4(inline_len);
	uint16_t tlv_bytes = (uint16_t)(0x2cu + 4u + inline_pad + 0x0cu);
	uint16_t tot_bytes = (uint16_t)(12u + tlv_bytes);
	if (out_cap < tot_bytes) return 0u;

	venice_p201_zero(out, tot_bytes);
	uint8_t *fp = out + 12u;
	venice_p201_wmi_tlv_hdr(fp, VENICE_P201_WMI_TAG_MGMT_TX_FP, 0x28u);
	venice_p201_w32_le(fp + 0x04u, vdev_id);
	venice_p201_w32_le(fp + 0x08u, desc_id);
	venice_p201_w32_le(fp + 0x0cu, chan_freq);
	venice_p201_w32_le(fp + 0x10u, (uint32_t)(dma_iova & 0xffffffffULL));
	venice_p201_w32_le(fp + 0x14u, (uint32_t)((dma_iova >> 32) & 0x1fULL));
	venice_p201_w32_le(fp + 0x18u, (uint32_t)frame_len);
	venice_p201_w32_le(fp + 0x1cu, (uint32_t)inline_len);
	venice_p201_w32_le(fp + 0x28u, 0xffffffffu);

	uint8_t *q = fp + 0x2cu;
	venice_p201_wmi_tlv_hdr(q, VENICE_P201_WMI_TAG_ARRAY_BYTE, inline_pad);
	venice_p201_copy(q + 4u, frame, inline_len);
	q += 4u + inline_pad;
	venice_p201_wmi_tlv_hdr(q, VENICE_P201_WMI_TAG_MGMT_TX_SEND_PRM, 0x08u);
	return venice_p201_wmi_wrap_htc(out, ep, VENICE_P201_WMI_CMD_MGMT_TX_SEND, tlv_bytes);
}

/* ---- 4. Hardened WPA2-PSK M3 RSN IE / Key RSC / GTK index 1..3 ---- */
static inline bool
venice_p201_extract_rsn_ie(const uint8_t *ies, uint32_t ies_len,
    uint8_t *out_rsn, uint32_t out_cap, uint8_t *out_len)
{
	if (out_len) *out_len = 0u;
	if (!ies || !out_rsn) return false;
	uint32_t pos = 0u;
	while (pos + 2u <= ies_len) {
		uint8_t eid = ies[pos], elen = ies[pos + 1u];
		if (pos + 2u + (uint32_t)elen > ies_len) break;
		if (eid == 0x30u) {
			uint32_t tot = 2u + (uint32_t)elen;
			if (elen < 18u || tot > out_cap || tot > 255u) return false;
			venice_p201_copy(out_rsn, ies + pos, tot);
			if (out_len) *out_len = (uint8_t)tot;
			return true;
		}
		pos += 2u + (uint32_t)elen;
	}
	return false;
}

static inline uint64_t
venice_p201_eapol_key_rsc_le(const uint8_t *eth, uint32_t eth_len)
{
	if (!eth || eth_len < 18u + 95u) return 0ULL;
	return venice_p201_r64_le(eth + 18u + 49u);
}

static inline int
venice_p201_validate_m3_keydata(const uint8_t *plain, uint32_t plain_len,
    const uint8_t *expected_rsn, uint8_t expected_rsn_len, bool require_rsn_ie,
    uint8_t out_gtk[VENICE_P201_CCMP128_KEY_LEN], uint8_t *out_gtk_id)
{
	if (out_gtk_id) *out_gtk_id = 0u;
	if (!plain || !out_gtk || plain_len < 22u) return -71;
	bool saw_rsn = false, saw_gtk = false;
	uint32_t pos = 0u;
	while (pos + 2u <= plain_len) {
		uint8_t eid = plain[pos], elen = plain[pos + 1u];
		if (eid == 0xddu && elen == 0u) break;
		if (pos + 2u + (uint32_t)elen > plain_len) return -71;
		if (eid == 0x30u) {
			uint32_t tot = 2u + (uint32_t)elen;
			if (elen < 18u) return -71;
			if (expected_rsn && expected_rsn_len > 0u &&
			    (tot != (uint32_t)expected_rsn_len ||
			     !venice_p201_ct_eq(plain + pos, expected_rsn, tot))) {
				return -80;
			}
			saw_rsn = true;
		} else if (eid == 0xddu && elen >= 6u + VENICE_P201_CCMP128_KEY_LEN &&
		    plain[pos + 2u] == 0x00u && plain[pos + 3u] == 0x0fu &&
		    plain[pos + 4u] == 0xacu && plain[pos + 5u] == 0x01u) {
			uint8_t glen = (uint8_t)(elen - 6u);
			uint8_t gid = (uint8_t)(plain[pos + 6u] & 0x03u);
			if (glen != VENICE_P201_CCMP128_KEY_LEN || gid < 1u || gid > 3u) return -71;
			venice_p201_copy(out_gtk, plain + pos + 8u, VENICE_P201_CCMP128_KEY_LEN);
			if (out_gtk_id) *out_gtk_id = gid;
			saw_gtk = true;
		}
		pos += 2u + (uint32_t)elen;
	}
	if ((require_rsn_ie || (expected_rsn && expected_rsn_len > 0u)) && !saw_rsn) return -80;
	if (!saw_gtk) return -71;
	return 0;
}

#endif /* VENICE_FIG_P201_H */
