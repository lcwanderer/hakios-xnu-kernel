// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Header-only Fig v2 (WCN8841) STA connection/auth WMI codecs, minimal 802.11
 * Auth/Assoc frame helpers, state machine, and venice-fig-ifnet bridge contract.
 *
 * Intentionally decoupled from wifi.o exports/imports so it adds zero live
 * side effects until on-device scan confirms ap > 0 and the venice-fig-ifnet
 * triplet (net.o / lx.o / sta.o) is linked alongside wifi.o.
 *
 * NOTE: struct fig_provider in fig_cfg_bridge.h (QMI WLAN_CFG 0x23) collides in
 * name with struct fig_provider in drivers/venice-fig-ifnet/src/fig_ifnet.h;
 * keep all ifnet bridge types prefixed venice_fig_ifnet_* in this header and
 * bind through a separate thin TU when integrating live networking.
 *
 * Command IDs and TLV tags verified directly against stock qca_cld3_fig_v2.ko:
 *   - send_vdev_start_cmd_tlv   (0xe4758..0xe48b0): 0x5003, fp 0x58/0x8c, ch 0x50/0x18, arr 0x12
 *   - send_vdev_restart_cmd     (0xe4870):          0x5004 (same layout as vdev_start)
 *   - send_vdev_up_cmd_tlv      (0xe4eb8..0xe4f50): 0x5005, fp 0x5c/0x24
 *   - send_vdev_stop_cmd_tlv    (0xe43a4..0xe4450): 0x5006, fp 0x5d/0x04
 *   - send_vdev_down_cmd_tlv    (0xe44c8..0xe4548): 0x5007, fp 0x5e/0x04
 *   - send_peer_assoc_cmd_tlv   (0xe6eb8..0xe7060): 0x6005, fp 0x65/0x178, arr 0x11 x2, vht 0x66/0x14
 *   - send_mgmt_cmd_tlv         (0xe81d0..0xe83d8): 0x7008, fp 0x1a6/0x28, arr 0x11, ext 0x284/0x08
 */
#ifndef VENICE_FIG_CONNECT_H
#define VENICE_FIG_CONNECT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "venice_fig_wmi.h"

#define VENICE_WMI_CMD_VDEV_START        0x5003u
#define VENICE_WMI_CMD_VDEV_RESTART      0x5004u
#define VENICE_WMI_CMD_VDEV_UP           0x5005u
#define VENICE_WMI_CMD_VDEV_STOP         0x5006u
#define VENICE_WMI_CMD_VDEV_DOWN         0x5007u
#define VENICE_WMI_CMD_PEER_ASSOC        0x6005u
#define VENICE_WMI_CMD_MGMT_TX           0x7008u

#define VENICE_WMI_TLV_VDEV_START_FP     0x58u
#define VENICE_WMI_TLV_VDEV_UP_FP        0x5cu
#define VENICE_WMI_TLV_VDEV_STOP_FP      0x5du
#define VENICE_WMI_TLV_VDEV_DOWN_FP      0x5eu
#define VENICE_WMI_TLV_PEER_ASSOC_FP     0x65u
#define VENICE_WMI_TLV_VHT_RATE_SET      0x66u
#define VENICE_WMI_TLV_MGMT_TX_FP        0x1a6u
#define VENICE_WMI_TLV_MGMT_TX_EXT       0x284u

/* Minimal peer_flags bits verified in wmi_peer_assoc_cmd_fill_params (0xff518..0xff55c) */
#define VENICE_WMI_PEER_FLAG_AUTH        0x00000001u
#define VENICE_WMI_PEER_FLAG_QOS         0x00000002u
#define VENICE_WMI_PEER_FLAG_NEED_PTK_4W 0x00000004u
#define VENICE_WMI_PEER_FLAG_APSD        0x00000800u

/* 802.11 management frame FC bytes */
#define VENICE_DOT11_FC_ASSOC_REQ        0x00u
#define VENICE_DOT11_FC_ASSOC_RESP       0x10u
#define VENICE_DOT11_FC_AUTH             0xb0u
#define VENICE_DOT11_FC_DEAUTH           0xc0u

#define VENICE_DOT11_AUTH_ALG_OPEN       0u
#define VENICE_DOT11_AUTH_ALG_SAE        3u
#define VENICE_ETHERTYPE_EAPOL           0x888eu

/* Key info bits in IEEE 802.11i EAPOL-Key frame (big-endian u16 @ payload+5). */
#define VENICE_EAPOL_KEY_INFO_PAIRWISE   0x0008u
#define VENICE_EAPOL_KEY_INFO_INSTALL    0x0040u
#define VENICE_EAPOL_KEY_INFO_ACK        0x0080u
#define VENICE_EAPOL_KEY_INFO_MIC        0x0100u
#define VENICE_EAPOL_KEY_INFO_SECURE     0x0200u

enum venice_fig_auth_mode {
	VENICE_FIG_AUTH_OPEN = 0,
	VENICE_FIG_AUTH_WPA2_PSK,
	VENICE_FIG_AUTH_WPA3_SAE,
	VENICE_FIG_AUTH_WPA2_WPA3_TRANSITION,
	VENICE_FIG_AUTH_ENTERPRISE,
};

/* Optional supplicant handoff hooks for host-driven WPA2 4-way EAPOL and WPA3-SAE. */
struct venice_fig_auth_hooks {
	void *ctx;
	int (*sae_build_commit)(void *ctx, const uint8_t bssid[6], const uint8_t sa[6],
	    uint8_t *out, uint16_t cap, uint16_t *out_len);
	int (*sae_handle_resp)(void *ctx, uint16_t seq, uint16_t status,
	    const uint8_t *body, uint16_t body_len,
	    uint8_t *confirm_out, uint16_t confirm_cap, uint16_t *confirm_len);
	int (*eapol_handle_m1_m3)(void *ctx, uint8_t msg_num,
	    const uint8_t *eapol, uint16_t len,
	    uint8_t *reply_out, uint16_t reply_cap, uint16_t *reply_len,
	    uint8_t ptk_out[16], bool *port_ready_out);
};

enum venice_fig_sta_state {
	VENICE_FIG_STA_IDLE = 0,
	VENICE_FIG_STA_VDEV_STARTED,
	VENICE_FIG_STA_AUTH_SENT,
	VENICE_FIG_STA_AUTH_OK,
	VENICE_FIG_STA_ASSOC_SENT,
	VENICE_FIG_STA_ASSOC_OK,
	VENICE_FIG_STA_PORT_OPEN,
	VENICE_FIG_STA_STOPPING,
	VENICE_FIG_STA_SAE_COMMIT_SENT,
	VENICE_FIG_STA_SAE_CONFIRM_SENT,
	VENICE_FIG_STA_EAPOL_4WAY,
};

struct venice_fig_sta_ctx {
	enum venice_fig_sta_state state;
	enum venice_fig_auth_mode auth_mode;
	uint64_t radio_epoch;
	uint64_t peer_epoch;
	uint32_t vdev_id;
	uint32_t freq_mhz;
	uint32_t beacon_int;
	uint32_t dtim_period;
	uint16_t aid;
	uint16_t last_status;
	uint8_t eapol_stage; /* bitmask: 1=M1, 2=M2, 4=M3, 8=M4 */
	bool sae_done;
	uint8_t self_mac[6];
	uint8_t bssid[6];
	bool hif_live;
	bool tx_ce;
	bool rx_ce;
	bool htt_tx;
	bool htt_rx;
	bool rx_worker;
	const struct venice_fig_auth_hooks *auth_hooks;
};

/* Mirrors drivers/venice-fig-ifnet/src/fig_ifnet.h:struct fig_path verbatim. */
struct venice_fig_ifnet_path {
	uint64_t radio_epoch;
	uint64_t peer_epoch;
	bool hif_live;
	bool tx_ce;
	bool rx_ce;
	bool htt_tx;
	bool htt_rx;
	bool rx_worker;
	bool associated;
	bool port_open;
};

static inline uint16_t
venice_wmi_pack_vdev_start_cmd(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint32_t freq_mhz, uint32_t beacon_int, uint32_t dtim_period,
    uint32_t flags, bool restart)
{
	const uint16_t tlv_len = 0x90u + 0x1cu + 0x04u; /* fp(144) + ch(28) + empty array_struc(4) = 176 */
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || freq_mhz == 0u || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	uint8_t *p = out + 12u;
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_VDEV_START_FP, 0x8cu);
	venice_wmi_w32(p + 0x04u, vdev_id);
	venice_wmi_w32(p + 0x0cu, beacon_int != 0u ? beacon_int : 100u);
	venice_wmi_w32(p + 0x10u, dtim_period != 0u ? dtim_period : 1u);
	venice_wmi_w32(p + 0x14u, flags);
	/* wmi_channel TLV (tag=0x50, len=0x18) at +0x90 (send_vdev_start_cmd_tlv @ 0xe47c8..0xe47d8) */
	uint8_t *ch = p + 0x90u;
	uint32_t mode = (freq_mhz < 3000u) ? 1u : 0u; /* MODE_11G / MODE_11A */
	venice_wmi_tlv_hdr(ch, VENICE_WMI_TLV_CHANNEL, 0x18u);
	venice_wmi_w32(ch + 0x04u, freq_mhz);
	venice_wmi_w32(ch + 0x08u, freq_mhz);
	venice_wmi_w32(ch + 0x10u, mode);
	venice_wmi_w32(ch + 0x14u, 0x00141400u);
	venice_wmi_w32(ch + 0x18u, 0x00141400u);
	/* Trailing empty noa_descriptors array_struc (tag=0x12, len=0) at +0xac */
	venice_wmi_tlv_hdr(p + 0xacu, VENICE_WMI_TLV_ARRAY_STRUC, 0u);
	return venice_wmi_wrap_htc(out, ep,
	    restart ? VENICE_WMI_CMD_VDEV_RESTART : VENICE_WMI_CMD_VDEV_START, tlv_len);
}

static inline uint16_t
venice_wmi_pack_vdev_up(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint16_t assoc_id, const uint8_t bssid[6], uint32_t bcn_tx_rate)
{
	const uint16_t tlv_len = 0x28u; /* 4 B hdr + 0x24 body */
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || !bssid || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	uint8_t *p = out + 12u;
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_VDEV_UP_FP, 0x24u);
	venice_wmi_w32(p + 0x04u, vdev_id);
	venice_wmi_w32(p + 0x08u, (uint32_t)assoc_id);
	venice_wmi_w32(p + 0x0cu, venice_wmi_r32(bssid));
	venice_wmi_w32(p + 0x10u, (uint32_t)venice_wmi_r16(bssid + 4u));
	venice_wmi_w32(p + 0x14u, bcn_tx_rate);
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_VDEV_UP, tlv_len);
}

static inline uint16_t
venice_wmi_pack_vdev_stop(uint8_t *out, uint16_t out_cap, uint8_t ep, uint32_t vdev_id)
{
	const uint16_t tlv_len = 8u;
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	venice_wmi_tlv_hdr(out + 12u, VENICE_WMI_TLV_VDEV_STOP_FP, 4u);
	venice_wmi_w32(out + 16u, vdev_id);
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_VDEV_STOP, tlv_len);
}

static inline uint16_t
venice_wmi_pack_vdev_down(uint8_t *out, uint16_t out_cap, uint8_t ep, uint32_t vdev_id)
{
	const uint16_t tlv_len = 8u;
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	venice_wmi_tlv_hdr(out + 12u, VENICE_WMI_TLV_VDEV_DOWN_FP, 4u);
	venice_wmi_w32(out + 16u, vdev_id);
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_VDEV_DOWN, tlv_len);
}

/* Pack WMI_PEER_ASSOC_CMDID (0x6005) minimal base TLVs (fp 0x65/0x178 + legacy/ht rate arrays + vht 0x66/0x14).
 * Extended HE/EHT/MLO TLVs must be added when negotiating 11ax/11be associations. */
static inline uint16_t
venice_wmi_pack_peer_assoc_basic(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, const uint8_t peer_mac[6], uint32_t peer_flags,
    const uint8_t *legacy_rates, uint32_t num_legacy,
    const uint8_t *ht_rates, uint32_t num_ht)
{
	if (!out || !peer_mac) return 0u;
	if (num_legacy > 32u || num_ht > 32u) return 0u;
	if (num_legacy != 0u && !legacy_rates) return 0u;
	if (num_ht != 0u && !ht_rates) return 0u;
	uint16_t leg_pad = venice_wmi_align4((uint16_t)num_legacy);
	uint16_t ht_pad = venice_wmi_align4((uint16_t)num_ht);
	uint16_t tlv_len = (uint16_t)(0x17cu + 4u + leg_pad + 4u + ht_pad + 0x18u);
	uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	uint8_t *p = out + 12u;
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_PEER_ASSOC_FP, 0x178u);
	venice_wmi_w32(p + 0x0cu, venice_wmi_r32(peer_mac));
	venice_wmi_w32(p + 0x10u, (uint32_t)venice_wmi_r16(peer_mac + 4u));
	venice_wmi_w32(p + 0x14u, vdev_id);
	venice_wmi_w32(p + 0x18u, peer_flags);
	venice_wmi_w32(p + 0x48u, num_legacy);
	venice_wmi_w32(p + 0x4cu, num_ht);
	uint8_t *q = p + 0x17cu;
	venice_wmi_tlv_hdr(q, VENICE_WMI_TLV_ARRAY_BYTE, leg_pad);
	q += 4u;
	if (num_legacy != 0u) memcpy(q, legacy_rates, num_legacy);
	q += leg_pad;
	venice_wmi_tlv_hdr(q, VENICE_WMI_TLV_ARRAY_BYTE, ht_pad);
	q += 4u;
	if (num_ht != 0u) memcpy(q, ht_rates, num_ht);
	q += ht_pad;
	venice_wmi_tlv_hdr(q, VENICE_WMI_TLV_VHT_RATE_SET, 0x14u);
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_PEER_ASSOC, tlv_len);
}

/* Pack WMI_MGMT_TX_SEND_CMDID (0x7008, send_mgmt_cmd_tlv @ 0xe81d0..0xe83d8). */
static inline uint16_t
venice_wmi_pack_mgmt_tx(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint32_t desc_id, uint32_t chan_freq,
    const uint8_t *frame, uint16_t frame_len)
{
	if (!out || !frame || frame_len < 24u) return 0u;
	uint16_t fpad = venice_wmi_align4(frame_len);
	uint16_t tlv_len = (uint16_t)(0x2cu + 4u + fpad + 0x0cu);
	uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	uint8_t *p = out + 12u;
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_MGMT_TX_FP, 0x28u);
	venice_wmi_w32(p + 0x04u, vdev_id);
	venice_wmi_w32(p + 0x08u, desc_id);
	venice_wmi_w32(p + 0x0cu, chan_freq);
	venice_wmi_w32(p + 0x18u, (uint32_t)frame_len);
	venice_wmi_w32(p + 0x1cu, (uint32_t)frame_len);
	venice_wmi_w32(p + 0x28u, 0xffffffffu); /* tx_power default */
	uint8_t *q = p + 0x2cu;
	venice_wmi_tlv_hdr(q, VENICE_WMI_TLV_ARRAY_BYTE, fpad);
	memcpy(q + 4u, frame, frame_len);
	q += 4u + fpad;
	venice_wmi_tlv_hdr(q, VENICE_WMI_TLV_MGMT_TX_EXT, 0x08u);
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_MGMT_TX, tlv_len);
}

/* Build 802.11 Open System Authentication request (30 B). */
static inline uint16_t
venice_dot11_build_auth_req(uint8_t *out, uint16_t out_cap,
    const uint8_t bssid[6], const uint8_t sa[6], uint16_t seq)
{
	const uint16_t n = 30u;
	if (!out || !bssid || !sa || out_cap < n) return 0u;
	memset(out, 0, n);
	out[0] = VENICE_DOT11_FC_AUTH;
	memcpy(out + 4u, bssid, 6u);
	memcpy(out + 10u, sa, 6u);
	memcpy(out + 16u, bssid, 6u);
	venice_wmi_w16(out + 22u, (uint16_t)(seq << 4));
	venice_wmi_w16(out + 24u, 0u); /* Open System */
	venice_wmi_w16(out + 26u, 1u); /* Auth seq = 1 */
	venice_wmi_w16(out + 28u, 0u); /* Status = 0 */
	return n;
}

/* Build minimal 802.11 Association Request (header + cap + listen_int + SSID + supported rates). */
static inline uint16_t
venice_dot11_build_assoc_req(uint8_t *out, uint16_t out_cap,
    const uint8_t bssid[6], const uint8_t sa[6], uint16_t seq,
    const char *ssid, size_t ssid_len, const uint8_t *rates, uint8_t n_rates)
{
	if (!out || !bssid || !sa || ssid_len > 32u || n_rates == 0u || n_rates > 8u || !rates) {
		return 0u;
	}
	uint16_t n = (uint16_t)(24u + 4u + 2u + ssid_len + 2u + n_rates);
	if (out_cap < n) return 0u;
	memset(out, 0, n);
	out[0] = VENICE_DOT11_FC_ASSOC_REQ;
	memcpy(out + 4u, bssid, 6u);
	memcpy(out + 10u, sa, 6u);
	memcpy(out + 16u, bssid, 6u);
	venice_wmi_w16(out + 22u, (uint16_t)(seq << 4));
	venice_wmi_w16(out + 24u, 0x0421u); /* ESS + short preamble + short slot */
	venice_wmi_w16(out + 26u, 10u);     /* listen interval */
	uint16_t pos = 28u;
	out[pos++] = 0u; /* SSID IE */
	out[pos++] = (uint8_t)ssid_len;
	if (ssid_len != 0u && ssid) {
		memcpy(out + pos, ssid, ssid_len);
		pos = (uint16_t)(pos + ssid_len);
	}
	out[pos++] = 1u; /* Supported Rates IE */
	out[pos++] = n_rates;
	memcpy(out + pos, rates, n_rates);
	return n;
}

static inline bool
venice_dot11_parse_auth_resp(const uint8_t *frame, uint16_t len, uint16_t *out_status)
{
	if (!frame || len < 30u || frame[0] != VENICE_DOT11_FC_AUTH) return false;
	if (venice_wmi_r16(frame + 26u) != 2u) return false; /* seq 2 = AP response */
	if (out_status) *out_status = venice_wmi_r16(frame + 28u);
	return true;
}

static inline bool
venice_dot11_parse_assoc_resp(const uint8_t *frame, uint16_t len,
    uint16_t *out_status, uint16_t *out_aid)
{
	if (!frame || len < 30u || frame[0] != VENICE_DOT11_FC_ASSOC_RESP) return false;
	if (out_status) *out_status = venice_wmi_r16(frame + 26u);
	if (out_aid) *out_aid = (uint16_t)(venice_wmi_r16(frame + 28u) & 0x3fffu);
	return true;
}

/* STA state machine transitions. */
static inline void
venice_fig_sta_init(struct venice_fig_sta_ctx *ctx, uint64_t radio_epoch,
    uint32_t vdev_id, const uint8_t self_mac[6])
{
	memset(ctx, 0, sizeof(*ctx));
	ctx->state = VENICE_FIG_STA_IDLE;
	ctx->radio_epoch = radio_epoch;
	ctx->vdev_id = vdev_id;
	if (self_mac) memcpy(ctx->self_mac, self_mac, 6u);
}

static inline int
venice_fig_sta_on_vdev_started(struct venice_fig_sta_ctx *ctx, const uint8_t bssid[6],
    uint32_t freq_mhz, uint32_t beacon_int, uint32_t dtim_period)
{
	if (!ctx || !bssid || freq_mhz == 0u || ctx->state != VENICE_FIG_STA_IDLE) return -1;
	memcpy(ctx->bssid, bssid, 6u);
	ctx->freq_mhz = freq_mhz;
	ctx->beacon_int = beacon_int != 0u ? beacon_int : 100u;
	ctx->dtim_period = dtim_period != 0u ? dtim_period : 1u;
	ctx->state = VENICE_FIG_STA_VDEV_STARTED;
	return 0;
}

static inline int
venice_fig_sta_on_auth_sent(struct venice_fig_sta_ctx *ctx)
{
	if (!ctx || ctx->state != VENICE_FIG_STA_VDEV_STARTED) return -1;
	ctx->state = VENICE_FIG_STA_AUTH_SENT;
	return 0;
}

static inline int
venice_fig_sta_on_auth_resp(struct venice_fig_sta_ctx *ctx, uint16_t status)
{
	if (!ctx || ctx->state != VENICE_FIG_STA_AUTH_SENT) return -1;
	ctx->last_status = status;
	if (status != 0u) {
		ctx->state = VENICE_FIG_STA_STOPPING;
		return -2;
	}
	ctx->state = VENICE_FIG_STA_AUTH_OK;
	return 0;
}

static inline int
venice_fig_sta_on_assoc_sent(struct venice_fig_sta_ctx *ctx)
{
	if (!ctx || ctx->state != VENICE_FIG_STA_AUTH_OK) return -1;
	ctx->state = VENICE_FIG_STA_ASSOC_SENT;
	return 0;
}

static inline int
venice_fig_sta_on_assoc_resp(struct venice_fig_sta_ctx *ctx, uint16_t status, uint16_t aid)
{
	if (!ctx || ctx->state != VENICE_FIG_STA_ASSOC_SENT) return -1;
	ctx->last_status = status;
	if (status != 0u || aid == 0u) {
		ctx->state = VENICE_FIG_STA_STOPPING;
		return -2;
	}
	ctx->aid = aid;
	ctx->peer_epoch++;
	ctx->state = VENICE_FIG_STA_ASSOC_OK;
	return 0;
}

static inline int
venice_fig_sta_set_port_open(struct venice_fig_sta_ctx *ctx, bool open)
{
	if (!ctx) return -1;
	if (open) {
		if (ctx->state != VENICE_FIG_STA_ASSOC_OK && ctx->state != VENICE_FIG_STA_PORT_OPEN) {
			return -1;
		}
		ctx->state = VENICE_FIG_STA_PORT_OPEN;
		return 0;
	}
	if (ctx->state == VENICE_FIG_STA_PORT_OPEN) {
		ctx->state = VENICE_FIG_STA_ASSOC_OK;
	}
	return 0;
}

static inline void
venice_fig_sta_begin_stop(struct venice_fig_sta_ctx *ctx)
{
	if (!ctx) return;
	ctx->state = VENICE_FIG_STA_STOPPING;
	ctx->aid = 0u;
}

/* Matches drivers/venice-fig-ifnet/README.md Ethernet contract:
 * 14..1514 bytes, ordinary Ethernet ethertype (IPv4 0x0800, ARP 0x0806, IPv6 0x86dd). */
static inline bool
venice_fig_ifnet_eth_allowed(const uint8_t *frame, size_t len)
{
	if (!frame || len < 14u || len > 1514u) return false;
	uint16_t etype = (uint16_t)(((uint16_t)frame[12] << 8) | (uint16_t)frame[13]);
	return etype == 0x0800u || etype == 0x0806u || etype == 0x86ddu;
}

static inline int
venice_fig_ifnet_snapshot(const struct venice_fig_sta_ctx *ctx, struct venice_fig_ifnet_path *out)
{
	if (!ctx || !out) return -1;
	memset(out, 0, sizeof(*out));
	out->radio_epoch = ctx->radio_epoch;
	out->peer_epoch = ctx->peer_epoch;
	out->hif_live = ctx->hif_live;
	out->tx_ce = ctx->tx_ce;
	out->rx_ce = ctx->rx_ce;
	out->htt_tx = ctx->htt_tx;
	out->htt_rx = ctx->htt_rx;
	out->rx_worker = ctx->rx_worker;
	out->associated = (ctx->state == VENICE_FIG_STA_ASSOC_OK ||
	    ctx->state == VENICE_FIG_STA_PORT_OPEN);
	out->port_open = (ctx->state == VENICE_FIG_STA_PORT_OPEN);
	return 0;
}

static inline int
venice_fig_ifnet_tx_gate(const struct venice_fig_sta_ctx *ctx,
    uint64_t radio_epoch, uint64_t peer_epoch, const uint8_t *eth, size_t len)
{
	if (!ctx || !venice_fig_ifnet_eth_allowed(eth, len)) return -22;
	if (!ctx->hif_live || !ctx->tx_ce || !ctx->htt_tx ||
	    ctx->state != VENICE_FIG_STA_PORT_OPEN) {
		return -100;
	}
	if (ctx->radio_epoch != radio_epoch || ctx->peer_epoch != peer_epoch) return -116;
	return 0;
}

/* Build 802.11 Auth frame for Open System (alg=0, seq=1) or SAE Commit/Confirm (alg=3, seq=1/2). */
static inline uint16_t
venice_dot11_build_auth_req_ex(uint8_t *out, uint16_t out_cap,
    const uint8_t bssid[6], const uint8_t sa[6], uint16_t seq_hdr,
    uint16_t auth_alg, uint16_t auth_seq, uint16_t status,
    const uint8_t *body, uint16_t body_len)
{
	if (!out || !bssid || !sa) return 0u;
	if (body_len > 0u && !body) return 0u;
	uint32_t total = 30u + (uint32_t)body_len;
	if (total > (uint32_t)out_cap) return 0u;
	memset(out, 0, 30u);
	out[0] = VENICE_DOT11_FC_AUTH;
	memcpy(out + 4u, bssid, 6u);
	memcpy(out + 10u, sa, 6u);
	memcpy(out + 16u, bssid, 6u);
	venice_wmi_w16(out + 22u, (uint16_t)(seq_hdr << 4));
	venice_wmi_w16(out + 24u, auth_alg);
	venice_wmi_w16(out + 26u, auth_seq);
	venice_wmi_w16(out + 28u, status);
	if (body_len > 0u) memcpy(out + 30u, body, body_len);
	return (uint16_t)total;
}

/* Build 802.11 Association Request appending an RSN IE (WPA2-PSK / WPA3-SAE / transition). */
static inline uint16_t
venice_dot11_build_assoc_req_rsn(uint8_t *out, uint16_t out_cap,
    const uint8_t bssid[6], const uint8_t sa[6], uint16_t seq,
    const char *ssid, size_t ssid_len, const uint8_t *rates, uint8_t n_rates,
    bool sae, bool mfpc, bool mfpr)
{
	uint16_t base = venice_dot11_build_assoc_req(out, out_cap, bssid, sa, seq,
	    ssid, ssid_len, rates, n_rates);
	if (base == 0u) return 0u;
	/* Standard 20 B RSN IE body (22 B with EID+len): ver=1, CCMP group/pairwise, AKM, rsn_caps. */
	if ((uint32_t)base + 22u > (uint32_t)out_cap) return 0u;
	uint8_t *rsn = out + base;
	rsn[0] = 48u; /* EID RSN */
	rsn[1] = 20u;
	venice_wmi_w16(rsn + 2u, 1u);
	rsn[4] = 0x00u; rsn[5] = 0x0fu; rsn[6] = 0xacu; rsn[7] = 4u; /* CCMP-128 group */
	venice_wmi_w16(rsn + 8u, 1u);
	rsn[10] = 0x00u; rsn[11] = 0x0fu; rsn[12] = 0xacu; rsn[13] = 4u; /* CCMP-128 pairwise */
	venice_wmi_w16(rsn + 14u, 1u);
	rsn[16] = 0x00u; rsn[17] = 0x0fu; rsn[18] = 0xacu; rsn[19] = sae ? 8u : 2u; /* SAE or PSK */
	uint16_t caps = (uint16_t)((mfpc ? 0x0080u : 0u) | (mfpr ? 0x0040u : 0u));
	venice_wmi_w16(rsn + 20u, caps);
	return (uint16_t)(base + 22u);
}

/* Classify an Ethernet-framed EAPOL-Key (0x888e) message as M1..M4 (0 = not EAPOL-Key). */
static inline uint8_t
venice_dot11_parse_eapol_msg(const uint8_t *eth, size_t len, uint16_t *key_info_out)
{
	if (!eth || len < 14u + 99u) return 0u;
	uint16_t etype = (uint16_t)(((uint16_t)eth[12] << 8) | (uint16_t)eth[13]);
	if (etype != VENICE_ETHERTYPE_EAPOL) return 0u;
	const uint8_t *ep = eth + 14u;
	if (ep[1] != 3u) return 0u; /* EAPOL-Key type = 3 */
	uint16_t body_len = (uint16_t)(((uint16_t)ep[2] << 8) | (uint16_t)ep[3]);
	if (body_len < 95u || (size_t)(14u + 4u + body_len) > len) return 0u;
	uint16_t kinfo = (uint16_t)(((uint16_t)ep[5] << 8) | (uint16_t)ep[6]);
	if (key_info_out) *key_info_out = kinfo;
	if ((kinfo & VENICE_EAPOL_KEY_INFO_PAIRWISE) == 0u) return 0u;
	bool ack = (kinfo & VENICE_EAPOL_KEY_INFO_ACK) != 0u;
	bool mic = (kinfo & VENICE_EAPOL_KEY_INFO_MIC) != 0u;
	bool inst = (kinfo & VENICE_EAPOL_KEY_INFO_INSTALL) != 0u;
	bool sec = (kinfo & VENICE_EAPOL_KEY_INFO_SECURE) != 0u;
	if (ack && !mic) return 1u;
	if (!ack && mic && !sec) return 2u;
	if (ack && mic && inst) return 3u;
	if (!ack && mic && sec) return 4u;
	return 0u;
}

/* Handoff helper for WPA2-PSK / WPA3-SAE authentication state machine transitions. */
static inline int
venice_fig_sta_start_auth(struct venice_fig_sta_ctx *ctx, enum venice_fig_auth_mode mode,
    uint8_t *tx_frame, uint16_t tx_cap, uint16_t *tx_len)
{
	if (!ctx || ctx->state != VENICE_FIG_STA_VDEV_STARTED || !tx_frame || !tx_len) return -22;
	ctx->auth_mode = mode;
	ctx->sae_done = false;
	ctx->eapol_stage = 0u;
	if (mode == VENICE_FIG_AUTH_WPA3_SAE) {
		if (!ctx->auth_hooks || !ctx->auth_hooks->sae_build_commit) return -95; /* EOPNOTSUPP */
		uint8_t body[128];
		uint16_t blen = 0u;
		int rc = ctx->auth_hooks->sae_build_commit(ctx->auth_hooks->ctx,
		    ctx->bssid, ctx->self_mac, body, (uint16_t)sizeof(body), &blen);
		if (rc != 0) return rc;
		uint16_t fl = venice_dot11_build_auth_req_ex(tx_frame, tx_cap,
		    ctx->bssid, ctx->self_mac, 1u, VENICE_DOT11_AUTH_ALG_SAE, 1u, 0u, body, blen);
		if (fl == 0u) return -22;
		*tx_len = fl;
		ctx->state = VENICE_FIG_STA_SAE_COMMIT_SENT;
		return 0;
	}
	uint16_t fl = venice_dot11_build_auth_req(tx_frame, tx_cap, ctx->bssid, ctx->self_mac, 1u);
	if (fl == 0u) return -22;
	*tx_len = fl;
	ctx->state = VENICE_FIG_STA_AUTH_SENT;
	return 0;
}

static inline int
venice_fig_sta_on_eapol_rx(struct venice_fig_sta_ctx *ctx, const uint8_t *eth, size_t len,
    uint8_t *reply_out, uint16_t reply_cap, uint16_t *reply_len)
{
	if (!ctx || !eth) return -22;
	if (ctx->state != VENICE_FIG_STA_ASSOC_OK && ctx->state != VENICE_FIG_STA_EAPOL_4WAY &&
	    ctx->state != VENICE_FIG_STA_PORT_OPEN) {
		return -1;
	}
	uint16_t kinfo = 0u;
	uint8_t m = venice_dot11_parse_eapol_msg(eth, len, &kinfo);
	if (m != 1u && m != 3u) return -22;
	ctx->state = VENICE_FIG_STA_EAPOL_4WAY;
	ctx->eapol_stage |= (uint8_t)(1u << (m - 1u));
	if (!ctx->auth_hooks || !ctx->auth_hooks->eapol_handle_m1_m3) return -95;
	uint8_t ptk[16];
	bool port_ready = false;
	uint16_t rlen = 0u;
	int rc = ctx->auth_hooks->eapol_handle_m1_m3(ctx->auth_hooks->ctx, m, eth,
	    (uint16_t)len, reply_out, reply_cap, &rlen, ptk, &port_ready);
	memset(ptk, 0, sizeof(ptk));
	if (rc != 0) return rc;
	if (reply_len) *reply_len = rlen;
	ctx->eapol_stage |= (uint8_t)(1u << m); /* M2 or M4 queued */
	if (m == 3u && port_ready) {
		ctx->state = VENICE_FIG_STA_PORT_OPEN;
	}
	return 0;
}

#endif /* VENICE_FIG_CONNECT_H */
