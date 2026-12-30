/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v197 verified WMI_VDEV_INSTALL_KEY (0x5009) & HW TX SRNG helpers.
 *
 * Pure inline helpers only (<stdbool.h> and <stdint.h>): zero MMIO, zero
 * sleep, zero libc/memcpy/memset, zero float, zero logging side effects.
 * Zero fake keys, zero fake frames, zero SSID/PSK logging, zero PMIC/VRM edits.
 *
 * Every wire constant, register offset, descriptor bitfield, and BAR0 window
 * shift below is verified directly against the device's stock qca_cld3_fig_v2.ko:
 *
 * 1. WMI_VDEV_INSTALL_KEY_CMDID (0x5009)
 *    - send_setup_install_key_cmd_tlv @ 0x0e91f8..0x0e93a8
 *    - target_if_crypto_set_key       @ 0x035fc8..0x036510
 *    - wlan_crypto_cipher_to_wmi_cipher @ 0x0d67f4 (.rodata+0x1c3688)
 *      cipher_tbl[0..16] = [1,2,0,4,5,0,7,4,0,9,9,10,10,5,0,1,1]
 *      -> AES_CCM (idx 4) maps to WMI cipher 5; NONE (idx 0) -> 1; TKIP (idx 3) -> 4
 *    - Fixed-param TLV hdr tag=0x0060, len=0x0064 (100 B, total fixed 0x68 B)
 *    - Byte-array TLV hdr tag=0x0011, len=align4(key_len) at +0x68, key at +0x6c
 *    - Key flags: PAIRWISE=0x00000001u (target_if @ 0x3608c..0x360a0),
 *                 GROUP=0x00000002u    (target_if @ 0x36328..0x36330)
 *
 * 2. BAR0 windowing for UMAC registers >= 0x80000
 *    - hal_write32_mb @ 0x461200..0x461420:
 *      win = 0x40000000u | ((addr >> 19) & 0x3fu)
 *      write win to BAR0 + 0x3278, read back to confirm == win,
 *      access BAR0 + 0x80000u + (addr & 0x7ffffu)
 *
 * 3. Fig v2 HW TX SRNGs & bank register (hw_srng_table_fig, hal_fig_attach @ 0x45983c)
 *    - TCL_DATA (hal_type=0x05, ring 0, id=0x18, dir=SRC host->HW, esz=64 B = 16 dw):
 *        reg0 = 0x00a448c8 (stride 0x78), reg1 = 0x00a46000 (stride 0x08)
 *    - WBM2SW_RELEASE (hal_type=0x1c, ring 0, id=0x88, dir=DST HW->host, esz=32 B = 8 dw):
 *        reg0 = 0x00a3c73c (stride 0x78), reg1 = 0x00a3f078 (stride 0x08)
 *    - g_tcl_wbm_map_array (.data+0xa8f8):
 *        entry 0: tcl_ring=0, wbm_ring=0, rbm=5 (WBM_SW0_BM_ID)
 *    - hal_tx_config_rbm_mapping_be_fig @ 0x45b058: ret (no-op)
 *    - hal_tx_init_data_ring_be         @ 0x449378: ret (no-op)
 *    - hal_tx_populate_bank_register_bn @ 0x45f1c4:
 *        addr = 0x00a44074u + bank_id * 4u
 *        val  = (cfg & 0x1ffu) | (((cfg >> 9) & 0x7u) << 12) | (((cfg >> 12) & 0x3fu) << 17)
 *    - dp_tx_get_bank_profile @ 0x3d6ed0:
 *        encap_type = ETHERNET (2) -> cfg = (2u << 1) = 0x00000004u
 *    - sec_type_map (.data+0x00b600) = [7, 3, 1, 0, 4, 2, 6, 5, 8, 9, 10, 11]
 *    - dp_tx_gen_hw_desc_bn @ 0x4549a0 (64 B TCL_DATA_CMD)
 *    - dp_tx_comp_get_params_from_hal_desc_be @ 0x3d626c (32 B WBM2SW_RELEASE)
 *    - hal_srng_src_hw_init_generic @ 0x45a6e8 & hal_srng_dst_hw_init_fig @ 0x45a22c:
 *        reg0+0x00 BASE_LSB, reg0+0x04 BASE_MSB[7:0]|(words<<8),
 *        reg0+0x08 ENTRY_SZ (SRC) / ENTRY_SZ|(id<<8) (DST), reg0+0x10 MISC (bit7=init_done, bit6=en),
 *        SRC reg0+0x1c/0x20 TP_ADDR_LSB/MSB, reg0+0x30/0x34 INT_SETUP/LOW_THRESH,
 *        DST reg0+0x14/0x18 HP_ADDR_LSB/MSB, reg0+0x24 INT_SETUP,
 *        reg1+0x00 HP, reg1+0x04 TP.
 */
#ifndef VENICE_FIG_P197_H
#define VENICE_FIG_P197_H

#include <stdbool.h>
#include <stdint.h>

/* Log lines (strictly <= 148 B, zero SSID/PSK/key bytes). */
#define VENICE_P197_DPTX_FMT \
	"VENICE-WIFI6-DPTX: st=%s r=%u m=0x%x/0x%x b=%u iova=0x%x\n"
#define VENICE_P197_KEY_FMT \
	"VENICE-WIFI6-KEY: k=%s ix=%u ci=%u fl=0x%x kl=%u rc=%d\n"
#define VENICE_P197_TXSTAT_FMT \
	"VENICE-WIFI6-TXSTAT: en=%u ok=%u err=%u comp=%u drop=%u full=%u\n"

/* WMI_VDEV_INSTALL_KEY_CMDID & TLV constants (verified @ 0x0e91f8). */
#define VENICE_P197_WMI_CMD_INSTALL_KEY     0x00005009u
#define VENICE_P197_WMI_TLV_INSTALL_KEY_FP  0x0060u
#define VENICE_P197_WMI_LEN_INSTALL_KEY_FP  0x0064u /* 100 B payload -> 104 B w/ hdr */
#define VENICE_P197_WMI_TLV_BYTE_ARRAY      0x0011u
#define VENICE_P197_WMI_KEY_HDR_BYTES       (12u + 0x68u + 4u) /* 12 HTC/WMI + 104 FP + 4 key hdr */
#define VENICE_P197_WMI_KEY_MAX_BYTES       32u

#define VENICE_P197_KEY_FLAG_PAIRWISE       0x00000001u
#define VENICE_P197_KEY_FLAG_GROUP          0x00000002u

#define VENICE_P197_WMI_CIPHER_NONE         1u
#define VENICE_P197_WMI_CIPHER_WEP          2u
#define VENICE_P197_WMI_CIPHER_TKIP         4u
#define VENICE_P197_WMI_CIPHER_AES_CCM      5u

/* BAR0 window register constants (verified @ 0x4613bc..0x461410). */
#define VENICE_P197_BAR_WIN_REG             0x3278u
#define VENICE_P197_BAR_WIN_BASE            0x40000000u
#define VENICE_P197_BAR_WIN_APERTURE        0x00080000u
#define VENICE_P197_BAR_WIN_MASK            0x0007ffffu
#define VENICE_P197_UMAC_WIN_VAL            0x40000014u /* (0x00a3xxxx..0x00a4xxxx >> 19) == 0x14 */

/* Fig v2 UMAC TX SRNG registers (verified from hw_srng_table_fig). */
#define VENICE_P197_TCL_BANK0_REG           0x00a44074u
#define VENICE_P197_TCL_DATA0_REG0          0x00a448c8u
#define VENICE_P197_TCL_DATA0_REG1          0x00a46000u
#define VENICE_P197_TCL_DATA_RING_ID        0x18u
#define VENICE_P197_TCL_DATA_ESZ_BYTES      64u
#define VENICE_P197_TCL_DATA_ESZ_DW         16u

#define VENICE_P197_WBM_REL0_REG0           0x00a3c73cu
#define VENICE_P197_WBM_REL0_REG1           0x00a3f078u
#define VENICE_P197_WBM_REL_RING_ID         0x88u
#define VENICE_P197_WBM_REL_ESZ_BYTES       32u
#define VENICE_P197_WBM_REL_ESZ_DW          8u

#define VENICE_P197_WBM_SW0_RBM             5u /* g_tcl_wbm_map_array[0].rbm */
#define VENICE_P197_TCL_ENCAP_ETHERNET      2u /* dp_tx_get_bank_profile: (encap & 3) << 1 */
#define VENICE_P197_TCL_BANK_CFG_ETH        (VENICE_P197_TCL_ENCAP_ETHERNET << 1) /* 0x4u */

/* SRNG reg0 / reg1 relative offsets (verified from hal_fig_attach @ 0x45985c..0x4598f8). */
#define VENICE_P197_SRNG_BASE_LSB           0x00u
#define VENICE_P197_SRNG_BASE_MSB_SIZE      0x04u
#define VENICE_P197_SRNG_ID                 0x08u
#define VENICE_P197_SRNG_MISC               0x10u
#define VENICE_P197_SRNG_DST_HP_ADDR_LSB    0x14u
#define VENICE_P197_SRNG_DST_HP_ADDR_MSB    0x18u
#define VENICE_P197_SRNG_SRC_TP_ADDR_LSB    0x1cu
#define VENICE_P197_SRNG_SRC_TP_ADDR_MSB    0x20u
#define VENICE_P197_SRNG_DST_INT_SETUP      0x24u
#define VENICE_P197_SRNG_SRC_INT_SETUP      0x30u
#define VENICE_P197_SRNG_SRC_LOW_THRESH     0x34u
#define VENICE_P197_SRNG_HP                 0x00u /* reg1 + 0x00 */
#define VENICE_P197_SRNG_TP                 0x04u /* reg1 + 0x04 */

#define VENICE_P197_SRNG_MISC_ENABLE        0x40u /* bit 6 */
#define VENICE_P197_SRNG_MISC_INIT_DONE     0x80u /* bit 7 */
#define VENICE_P197_SRNG_MISC_SRC_EXTRA     0x02u /* hal_srng_src_hw_init_generic @ 0x45aac8: 0x42 */

/* Isolated Fig v2 DP TX DMA pool (disjoint from DP RX 0x93000000..0x9303ffff & RDDM 0x94000000). */
#define VENICE_P197_TX_IOVA                 0x93040000ULL
#define VENICE_P197_TX_DMA_BYTES            0x00020000u /* 128 KiB */
#define VENICE_P197_TX_OFF_TP_TCL           0x00000u    /* HW -> host shadow TP for TCL_DATA */
#define VENICE_P197_TX_OFF_HP_WBM           0x00040u    /* HW -> host shadow HP for WBM2SW_RELEASE */
#define VENICE_P197_TX_OFF_TCL_RING         0x01000u    /* 64 * 64 B = 4096 B */
#define VENICE_P197_TX_OFF_WBM_RING         0x02000u    /* 64 * 32 B = 2048 B */
#define VENICE_P197_TX_OFF_BUFS             0x04000u    /* 32 * 2048 B = 64 KiB */

#define VENICE_P197_TCL_RING_NENT           64u
#define VENICE_P197_TCL_RING_WORDS          (VENICE_P197_TCL_RING_NENT * VENICE_P197_TCL_DATA_ESZ_DW) /* 1024 */
#define VENICE_P197_WBM_RING_NENT           64u
#define VENICE_P197_WBM_RING_WORDS          (VENICE_P197_WBM_RING_NENT * VENICE_P197_WBM_REL_ESZ_DW)  /* 512 */
#define VENICE_P197_TX_BUF_COUNT            32u
#define VENICE_P197_TX_BUF_SIZE             2048u
#define VENICE_P197_TX_ETH_MIN              14u
#define VENICE_P197_TX_ETH_MAX              1514u

struct venice_p197_wbm_rel_info {
	bool     valid;
	bool     buf_or_desc;
	bool     internal_err;
	uint8_t  rbm;
	uint8_t  tx_status;
	uint16_t rate_or_flags;
	uint32_t cookie;
	uint64_t addr_raw;
};

struct venice_p197_tx_ring_state {
	uint64_t iova_base;
	uint32_t tcl_hp_dw;
	uint32_t tcl_tp_dw;
	uint32_t wbm_tp_dw;
	uint32_t wbm_hp_dw;
	uint32_t slot_in_use_mask; /* 32 TX buffer slots (bit i == 1 => in-flight) */
	uint32_t next_slot;
	uint32_t tx_ok;
	uint32_t tx_err;
	uint32_t comp_ok;
	uint32_t comp_err;
	uint32_t drop_bad;
	uint32_t drop_full;
	bool     ready;
};

static inline void
venice_p197_w16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static inline void
venice_p197_w32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline uint32_t
venice_p197_r32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void
venice_p197_zero_bytes(uint8_t *p, uint32_t n)
{
	for (uint32_t i = 0u; i < n; i++) p[i] = 0u;
}

static inline void
venice_p197_copy_bytes(uint8_t *dst, const uint8_t *src, uint32_t n)
{
	for (uint32_t i = 0u; i < n; i++) dst[i] = src[i];
}

/* Bootarg gate: default enabled on resident desktop, explicit wifi_tx_dp=0/1 overrides. */
static inline bool
venice_p197_tx_dp_enabled(bool resident_en, bool has_opt, uint32_t opt_val)
{
	if (has_opt) return opt_val != 0u;
	return resident_en;
}

/* Exact hal_write32_mb BAR0 window translation for UMAC register offsets >= 0x80000. */
static inline bool
venice_p197_bar_win_xlate(uint32_t reg_addr, uint32_t *out_win, uint32_t *out_bar_off)
{
	if (!out_win || !out_bar_off || reg_addr < VENICE_P197_BAR_WIN_APERTURE) {
		return false;
	}
	*out_win = VENICE_P197_BAR_WIN_BASE | ((reg_addr >> 19) & 0x3fu);
	*out_bar_off = VENICE_P197_BAR_WIN_APERTURE + (reg_addr & VENICE_P197_BAR_WIN_MASK);
	return true;
}

/* Exact hal_tx_populate_bank_register_bn @ 0x45f1c4..0x45f1f8. */
static inline uint32_t
venice_p197_encode_tx_bank_reg(uint32_t cfg)
{
	return (cfg & 0x1ffu) |
	    (((cfg >> 9) & 0x7u) << 12) |
	    (((cfg >> 12) & 0x3fu) << 17);
}

static inline uint32_t
venice_p197_tx_bank_addr(uint8_t bank_id)
{
	return VENICE_P197_TCL_BANK0_REG + (uint32_t)bank_id * 4u;
}

/* Pack HTC hdr (8 B) + WMI hdr (4 B) + WMI_VDEV_INSTALL_KEY_CMDID (0x5009) TLV payload.
 * Returns total byte length, or 0 on invalid arguments/buffer overflow. */
static inline uint16_t
venice_p197_pack_install_key_cmd(uint8_t *out, uint16_t cap, uint8_t ep,
    uint32_t vdev_id, const uint8_t peer_mac[6], uint32_t key_ix,
    uint32_t key_flags, uint32_t key_cipher, const uint8_t *key_data,
    uint16_t key_len, uint32_t txmic_len, uint32_t rxmic_len,
    const uint8_t rsc_opt[8])
{
	if (!out || !peer_mac || !key_data || key_len == 0u ||
	    key_len > VENICE_P197_WMI_KEY_MAX_BYTES) {
		return 0u;
	}
	uint16_t key_pad = (uint16_t)((key_len + 3u) & ~3u);
	uint16_t tlv_len = (uint16_t)(0x68u + 4u + key_pad);
	uint16_t tot_len = (uint16_t)(12u + tlv_len);
	if (tot_len > cap) return 0u;

	venice_p197_zero_bytes(out, tot_len);
	out[0] = ep;
	venice_p197_w16(out + 2u, (uint16_t)(4u + tlv_len));
	venice_p197_w32(out + 8u, (VENICE_P197_WMI_CMD_INSTALL_KEY & 0x00ffffffu) << 8);

	uint8_t *fp = out + 12u;
	/* Fixed-param TLV header: tag=0x0060, len=0x0064 (send_setup_install_key_cmd_tlv @ 0xe9240). */
	venice_p197_w32(fp + 0x00u,
	    ((uint32_t)VENICE_P197_WMI_TLV_INSTALL_KEY_FP << 16) |
	    VENICE_P197_WMI_LEN_INSTALL_KEY_FP);
	venice_p197_w32(fp + 0x04u, vdev_id);
	/* peer_macaddr: 4 bytes LE at +0x08, 2 bytes LE at +0x0c (0xe9280..0xe9288). */
	venice_p197_copy_bytes(fp + 0x08u, peer_mac, 4u);
	venice_p197_w32(fp + 0x0cu, (uint32_t)peer_mac[4] | ((uint32_t)peer_mac[5] << 8));
	venice_p197_w32(fp + 0x10u, key_ix);
	venice_p197_w32(fp + 0x14u, key_flags);
	venice_p197_w32(fp + 0x18u, key_cipher);
	if (rsc_opt) {
		venice_p197_copy_bytes(fp + 0x1cu, rsc_opt, 8u);
	}
	venice_p197_w32(fp + 0x54u, (uint32_t)key_len);
	/* Matches 0xe92a0..0xe92b8: write txmic/rxmic only when both are nonzero. */
	if (txmic_len != 0u && rxmic_len != 0u) {
		venice_p197_w32(fp + 0x58u, txmic_len);
		venice_p197_w32(fp + 0x5cu, rxmic_len);
	}
	/* Key byte-array TLV at +0x68: tag=0x0011, len=align4(key_len) (0xe92dc..0xe9300). */
	venice_p197_w32(fp + 0x68u,
	    ((uint32_t)VENICE_P197_WMI_TLV_BYTE_ARRAY << 16) | (uint32_t)key_pad);
	venice_p197_copy_bytes(fp + 0x6cu, key_data, key_len);
	return tot_len;
}

/* Pack 64-byte Fig v2 TCL_DATA_CMD descriptor (dp_tx_gen_hw_desc_bn @ 0x4549a0). */
static inline bool
venice_p197_pack_tcl_desc(uint8_t out[VENICE_P197_TCL_DATA_ESZ_BYTES],
    uint64_t buf_iova, uint32_t data_len, uint32_t cookie, uint8_t rbm,
    uint8_t vdev_id, uint8_t lmac_id, uint8_t bank_id, uint8_t tid,
    bool tid_overwrite, uint8_t encrypt_type, bool to_fw, uint16_t cmd_num)
{
	if (!out || buf_iova == 0ULL || data_len == 0u || data_len >= 0x4000u) {
		return false;
	}
	venice_p197_zero_bytes(out, VENICE_P197_TCL_DATA_ESZ_BYTES);
	uint32_t dw0 = (uint32_t)(buf_iova & 0xffffffffULL);
	uint32_t dw1 = (uint32_t)((buf_iova >> 32) & 0xffULL) |
	    (((uint32_t)rbm & 0x0fu) << 8) |
	    ((cookie & 0x000fffffu) << 12);
	uint32_t dw2 = (((uint32_t)vdev_id & 0x3fu) << 1) |
	    (((uint32_t)lmac_id & 0x01u) << 7) |
	    ((data_len & 0x3fffu) << 15) |
	    (to_fw ? (1u << 29) : 0u);
	uint32_t dw4 = ((uint32_t)bank_id & 0x3fu) |
	    (tid_overwrite ? ((((uint32_t)tid & 0x0fu) << 16) | (1u << 20)) : 0u);
	uint32_t dw6 = ((uint32_t)encrypt_type & 0x0fu) | (1u << 24);
	uint32_t dw13 = (uint32_t)cmd_num;
	venice_p197_w32(out + 0x00u, dw0);
	venice_p197_w32(out + 0x04u, dw1);
	venice_p197_w32(out + 0x08u, dw2);
	venice_p197_w32(out + 0x10u, dw4);
	venice_p197_w32(out + 0x18u, dw6);
	venice_p197_w32(out + 0x34u, dw13);
	return true;
}

/* Parse 32-byte Fig v2 WBM2SW_RELEASE descriptor (0x3d626c, 0x440a4c, 0x44950c). */
static inline bool
venice_p197_parse_wbm_rel(const uint8_t ent[VENICE_P197_WBM_REL_ESZ_BYTES],
    struct venice_p197_wbm_rel_info *out)
{
	if (!ent || !out) return false;
	out->valid = false;
	out->buf_or_desc = false;
	out->internal_err = false;
	out->rbm = 0u;
	out->tx_status = 0u;
	out->rate_or_flags = 0u;
	out->cookie = 0u;
	out->addr_raw = 0ULL;

	uint32_t dw0 = venice_p197_r32(ent + 0x00u);
	uint32_t dw1 = venice_p197_r32(ent + 0x04u);
	uint32_t dw2 = venice_p197_r32(ent + 0x08u);
	uint32_t dw7 = venice_p197_r32(ent + 0x1cu);
	if (dw0 == 0u && dw1 == 0u) return false;

	out->valid = true;
	out->buf_or_desc = ((ent[0x0bu] >> 6) & 1u) != 0u;
	out->internal_err = (dw2 >> 31) != 0u;
	out->rbm = (uint8_t)((dw1 >> 8) & 0x0fu);
	out->cookie = (dw1 >> 12) & 0x000fffffu;
	out->tx_status = (uint8_t)((dw2 >> 13) & 0x0fu);
	out->rate_or_flags = (uint16_t)(dw7 & 0x1fffu);
	out->addr_raw = (uint64_t)dw0 | ((uint64_t)(dw1 & 0xffu) << 32);
	return true;
}

static inline void
venice_p197_tx_state_reset(struct venice_p197_tx_ring_state *st, uint64_t iova_base)
{
	if (!st) return;
	st->iova_base = iova_base;
	st->tcl_hp_dw = 0u;
	st->tcl_tp_dw = 0u;
	st->wbm_tp_dw = 0u;
	st->wbm_hp_dw = 0u;
	st->slot_in_use_mask = 0u;
	st->next_slot = 0u;
	st->tx_ok = 0u;
	st->tx_err = 0u;
	st->comp_ok = 0u;
	st->comp_err = 0u;
	st->drop_bad = 0u;
	st->drop_full = 0u;
	st->ready = false;
}

static inline bool
venice_p197_tx_eth_allowed(const uint8_t *eth, uint32_t len)
{
	if (!eth || len < VENICE_P197_TX_ETH_MIN || len > VENICE_P197_TX_ETH_MAX) {
		return false;
	}
	uint16_t et = (uint16_t)(((uint16_t)eth[12] << 8) | (uint16_t)eth[13]);
	return et == 0x0800u || et == 0x0806u || et == 0x86ddu || et == 0x888eu;
}

/* Reserve a free TX DMA buffer slot (0..31) and check TCL ring space. */
static inline bool
venice_p197_tx_alloc_slot(struct venice_p197_tx_ring_state *st, uint32_t *out_slot)
{
	if (!st || !st->ready || !out_slot) return false;
	uint32_t next_hp = (st->tcl_hp_dw + VENICE_P197_TCL_DATA_ESZ_DW) % VENICE_P197_TCL_RING_WORDS;
	if (next_hp == st->tcl_tp_dw) {
		st->drop_full++;
		return false;
	}
	for (uint32_t k = 0u; k < VENICE_P197_TX_BUF_COUNT; k++) {
		uint32_t s = (st->next_slot + k) % VENICE_P197_TX_BUF_COUNT;
		if ((st->slot_in_use_mask & (1u << s)) == 0u) {
			st->slot_in_use_mask |= (1u << s);
			st->next_slot = (s + 1u) % VENICE_P197_TX_BUF_COUNT;
			*out_slot = s;
			return true;
		}
	}
	st->drop_full++;
	return false;
}

static inline void
venice_p197_tx_reclaim_cookie(struct venice_p197_tx_ring_state *st, uint32_t cookie, bool err)
{
	if (!st) return;
	uint32_t slot1 = cookie & 0xffffu;
	if (slot1 >= 1u && slot1 <= VENICE_P197_TX_BUF_COUNT) {
		st->slot_in_use_mask &= ~(1u << (slot1 - 1u));
	}
	if (err) st->comp_err++;
	else st->comp_ok++;
}

static inline bool
venice_p197_tx_commit_slot(struct venice_p197_tx_ring_state *st,
    uint8_t *dma_va, uint32_t slot, const uint8_t *eth, uint32_t len,
    uint8_t vdev_id, uint8_t lmac_id, uint8_t encrypt_type, uint32_t *out_hp_dw)
{
	if (!st || !st->ready || !dma_va || slot >= VENICE_P197_TX_BUF_COUNT ||
	    !venice_p197_tx_eth_allowed(eth, len)) {
		if (st) st->drop_bad++;
		return false;
	}
	if ((st->tcl_hp_dw % VENICE_P197_TCL_DATA_ESZ_DW) != 0u ||
	    st->tcl_hp_dw >= VENICE_P197_TCL_RING_WORDS) {
		st->tx_err++;
		return false;
	}
	uint32_t buf_off = VENICE_P197_TX_OFF_BUFS + slot * VENICE_P197_TX_BUF_SIZE;
	venice_p197_copy_bytes(dma_va + buf_off, eth, len);
	uint64_t biova = st->iova_base + (uint64_t)buf_off;
	uint32_t cookie = (slot + 1u) & 0xfffffu;
	uint32_t idx = st->tcl_hp_dw / VENICE_P197_TCL_DATA_ESZ_DW;
	uint8_t *desc = dma_va + VENICE_P197_TX_OFF_TCL_RING + idx * VENICE_P197_TCL_DATA_ESZ_BYTES;
	if (!venice_p197_pack_tcl_desc(desc, biova, len, cookie, VENICE_P197_WBM_SW0_RBM,
	    vdev_id, lmac_id, 0u, 0u, false, encrypt_type, false, (uint16_t)cookie)) {
		st->slot_in_use_mask &= ~(1u << slot);
		st->drop_bad++;
		return false;
	}
	st->tcl_hp_dw = (st->tcl_hp_dw + VENICE_P197_TCL_DATA_ESZ_DW) % VENICE_P197_TCL_RING_WORDS;
	st->tx_ok++;
	if (out_hp_dw) *out_hp_dw = st->tcl_hp_dw;
	return true;
}

#endif /* VENICE_FIG_P197_H */
