/* SPDX-License-Identifier: APSL-2.0 */
/*
 * AirPods SSP pairing, Apple AACP (L2CAP PSM 0x1001), AVDTP 1.3 / A2DP 1.3.2
 * (SBC & AAC-LC media framing), and HFP/SCO state machine for bt_host_v13.
 *
 * Pure: zero hardware access, zero locks, zero heap allocation, zero FP/SIMD,
 * zero BD_ADDR or link-key retention. Host-testable under -O2 and ASan/UBSan.
 *
 * Strictly honest: never spoofs peer devices, never bypasses SSP/authentication,
 * and never reports AACP/AVDTP/SCO open without valid peer signaling frames.
 */
#ifndef VENICE_BT_AIRPODS_PROTO_H
#define VENICE_BT_AIRPODS_PROTO_H

#include <stdbool.h>
#include <stdint.h>
#ifndef KERNEL
#include <stdio.h>
#endif
#include <string.h>

#include "bt_hci.h"

/* L2CAP Protocol/Service Multiplexers */
#define BT_PSM_SDP              0x0001u
#define BT_PSM_RFCOMM           0x0003u
#define BT_PSM_AVCTP            0x0017u
#define BT_PSM_AVDTP            0x0019u
#define BT_PSM_AACP             0x1001u

/* Table / reassembly bounds (kept compact for kernel .bss) */
#define BT_AP_MAX_HANDLES       4u
#define BT_AP_MAX_L2CAP         16u
#define BT_AP_MAX_REASM         4u
#define BT_AP_REASM_SIZE        1536u
#define BT_AP_SIG_REASM_SIZE    512u
#define BT_AP_DEFAULT_L2_MTU    672u
#define BT_AP_MIN_L2_MTU        48u
#define BT_AP_LINE_MAX          149u
#define BT_AP_LOG_CAP           32u

/* Audio codecs */
#define BT_AP_CODEC_NONE        0u
#define BT_AP_CODEC_SBC         1u
#define BT_AP_CODEC_AAC_LC      2u
#define BT_AP_CODEC_VENDOR      0xffu

/* HFP synchronous codecs */
#define BT_HFP_CODEC_NONE       0u
#define BT_HFP_CODEC_CVSD       1u
#define BT_HFP_CODEC_MSBC       2u

/* Aggregate link state (kern.hakios_bt_link_state) */
#define BT_LINK_ST_IDLE         0u
#define BT_LINK_ST_ACL_UP       1u
#define BT_LINK_ST_SSP_OK       2u
#define BT_LINK_ST_ENCRYPTED    3u
#define BT_LINK_ST_AACP_OPEN    4u
#define BT_LINK_ST_AVDTP_OPEN   5u
#define BT_LINK_ST_STREAMING    6u

/* Per-handle SSP pairing state */
#define BT_SSP_IDLE             0u
#define BT_SSP_CONN_UP          1u
#define BT_SSP_IO_REQ           2u
#define BT_SSP_IO_RSP           3u
#define BT_SSP_CONFIRM_WAIT     4u
#define BT_SSP_REPLY_SENT       5u
#define BT_SSP_COMPLETE_OK      6u
#define BT_SSP_LINK_KEY         7u
#define BT_SSP_AUTH_OK          8u
#define BT_SSP_ENCRYPTED        9u
#define BT_SSP_FAILED           10u

/* L2CAP channel state */
#define BT_L2ST_FREE            0u
#define BT_L2ST_PENDING         1u
#define BT_L2ST_CONFIG          2u
#define BT_L2ST_OPEN            3u
#define BT_L2ST_CLOSING         4u

/* AVDTP channel role */
#define BT_AVDTP_ROLE_NONE      0u
#define BT_AVDTP_ROLE_SIG       1u
#define BT_AVDTP_ROLE_MEDIA     2u

/* AVDTP stream state machine */
#define BT_AVDTP_ST_IDLE        0u
#define BT_AVDTP_ST_DISCOVERED  1u
#define BT_AVDTP_ST_CONFIGURED  2u
#define BT_AVDTP_ST_OPEN        3u
#define BT_AVDTP_ST_STREAMING   4u
#define BT_AVDTP_ST_SUSPENDED   5u
#define BT_AVDTP_ST_ABORTING    6u
#define BT_AVDTP_ST_ERROR       7u

/* AVDTP signaling IDs (AVDTP 1.3 Section 8.5) */
#define BT_AVDTP_SIG_DISCOVER          0x01u
#define BT_AVDTP_SIG_GET_CAPS          0x02u
#define BT_AVDTP_SIG_SET_CONFIG        0x03u
#define BT_AVDTP_SIG_GET_CONFIG        0x04u
#define BT_AVDTP_SIG_RECONFIGURE       0x05u
#define BT_AVDTP_SIG_OPEN              0x06u
#define BT_AVDTP_SIG_START             0x07u
#define BT_AVDTP_SIG_CLOSE             0x08u
#define BT_AVDTP_SIG_SUSPEND           0x09u
#define BT_AVDTP_SIG_ABORT             0x0au
#define BT_AVDTP_SIG_SECURITY_CTRL     0x0bu
#define BT_AVDTP_SIG_GET_ALL_CAPS      0x0cu
#define BT_AVDTP_SIG_DELAYREPORT       0x0du

/* HFP / SCO state */
#define BT_SCO_ST_IDLE          0u
#define BT_SCO_ST_SETUP_PENDING 1u
#define BT_SCO_ST_CONNECTED     2u
#define BT_SCO_ST_DISCONNECTING 3u

/* SSP flags bitmask (for btaudio_status.ssp_flags) */
#define BT_SSP_FLAG_SC_HOST     0x01u
#define BT_SSP_FLAG_SSP_HOST    0x02u
#define BT_SSP_FLAG_ENC_ON      0x04u
#define BT_SSP_FLAG_NUMERIC     0x08u
#define BT_SSP_FLAG_LINK_KEY    0x10u
#define BT_SSP_FLAG_SC_ENC      0x20u

struct bt_rtp_info {
	uint8_t  version;
	uint8_t  pt;
	uint8_t  marker;
	uint8_t  cc;
	uint16_t seq;
	uint32_t ts;
	uint32_t ssrc;
	unsigned payload_off;
	unsigned payload_len;
};

struct bt_sbc_media_info {
	uint8_t  fragmented;
	uint8_t  start;
	uint8_t  last;
	uint8_t  num_frames;
	unsigned data_off;
	unsigned data_len;
};

struct bt_aac_media_info {
	unsigned data_off;
	unsigned data_len;
	uint8_t  latm_mux_flag;
};

struct bt_ap_media_frame {
	bool     valid;
	bool     tx;
	uint16_t handle;
	uint16_t cid;
	uint8_t  codec;
	uint8_t  channels;
	uint32_t sample_rate;
	uint16_t rtp_seq;
	uint32_t rtp_ts;
	uint8_t  flags;
	const uint8_t *payload;
	unsigned payload_len;
};

struct bt_ssp_slot {
	uint16_t handle;
	uint8_t  state;
	uint8_t  io_cap_tx;
	uint8_t  oob_tx;
	uint8_t  auth_req_tx;
	uint8_t  io_cap_rx;
	uint8_t  oob_rx;
	uint8_t  auth_req_rx;
	uint8_t  key_type;
	uint8_t  enc_mode;      /* 0=off, 1=legacy/E0/AES, 2=SC AES-CCM */
	uint8_t  last_err;
	uint8_t  flags;
	bool     active;
	bool     sp_complete_seen;
	bool     link_key_seen;
};

struct bt_ap_l2_slot {
	uint16_t handle;
	uint16_t psm;
	uint16_t opener_cid;
	uint16_t peer_cid;
	uint16_t tx_mtu;
	uint16_t rx_mtu;
	uint8_t  id;
	uint8_t  state;
	uint8_t  role;          /* BT_AVDTP_ROLE_* for PSM 0x0019 */
	uint8_t  rfc_mode;      /* 0=basic, 3=ERTM, 4=streaming */
	bool     opened_tx;
	bool     cfg_tx_ok;
	bool     cfg_rx_ok;
	bool     used;
};

struct bt_ap_reasm_slot {
	uint16_t handle;
	uint16_t cid;
	uint16_t expected;
	uint16_t have;
	bool     tx;
	bool     active;
	uint8_t  buf[BT_AP_REASM_SIZE];
};

struct bt_aacp_state {
	uint32_t tx_frames;
	uint32_t rx_frames;
	uint32_t prefixed_frames;
	uint32_t alt_frames;
	uint32_t malformed;
	uint16_t last_opcode;
	uint16_t last_len;
	bool     has_handshake;
};

struct bt_avdtp_state {
	uint8_t  state;
	uint8_t  pending_txn;
	uint8_t  pending_sig;
	uint8_t  last_err;
	uint8_t  acp_seid;
	uint8_t  int_seid;
	uint8_t  codec;         /* BT_AP_CODEC_* (committed on SET_CONFIG/RECONFIG accept) */
	uint8_t  cand_codec;
	uint8_t  channels;
	uint8_t  cand_channels;
	uint8_t  sbc_min_bp;
	uint8_t  sbc_max_bp;
	uint8_t  aac_obj_type;
	uint8_t  aac_vbr;
	uint32_t sample_rate;
	uint32_t cand_sample_rate;
	uint32_t aac_bitrate;
	bool     cand_valid;
	uint32_t sig_cmds;
	uint32_t sig_accepts;
	uint32_t sig_rejects;
	uint32_t sig_gen_rej;
	uint32_t sig_malformed;
	uint32_t media_tx_pkts;
	uint32_t media_rx_pkts;
	uint32_t media_tx_bytes;
	uint32_t media_rx_bytes;
	uint32_t media_malformed;
	uint32_t rtp_gaps;
	uint32_t rtp_dups;
	uint16_t last_rx_seq;
	bool     has_rx_seq;
	bool     pending_valid;
	uint8_t  peer_pending_txn;
	uint8_t  peer_pending_sig;
	bool     peer_pending_valid;
	/* Per-direction signaling multi-packet reassembly */
	bool     sig_rx_active;
	uint8_t  sig_rx_txn;
	uint8_t  sig_rx_msg;
	uint8_t  sig_rx_id;
	uint8_t  sig_rx_rem;
	uint16_t sig_rx_len;
	uint8_t  sig_rx_buf[BT_AP_SIG_REASM_SIZE];
	bool     sig_tx_active;
	uint8_t  sig_tx_txn;
	uint8_t  sig_tx_msg;
	uint8_t  sig_tx_id;
	uint8_t  sig_tx_rem;
	uint16_t sig_tx_len;
	uint8_t  sig_tx_buf[BT_AP_SIG_REASM_SIZE];
};

struct bt_sco_state {
	uint8_t  state;
	uint8_t  codec;         /* BT_HFP_CODEC_* */
	uint8_t  path_in;
	uint8_t  path_out;
	uint8_t  last_err;
	uint8_t  mute_mic;
	uint8_t  mic_gain;      /* 0..15 */
	uint8_t  spk_gain;      /* 0..15 */
	uint16_t sco_handle;
	uint16_t acl_handle;
	uint32_t tx_pkts;
	uint32_t rx_pkts;
	uint32_t tx_bytes;
	uint32_t rx_bytes;
	uint32_t setup_ok;
	uint32_t setup_fail;
	uint32_t malformed;
};

struct bt_airpods_state {
	struct bt_ssp_slot      ssp[BT_AP_MAX_HANDLES];
	struct bt_ap_l2_slot    l2[BT_AP_MAX_L2CAP];
	struct bt_ap_reasm_slot reasm[BT_AP_MAX_REASM];
	struct bt_aacp_state    aacp;
	struct bt_avdtp_state   avdtp;
	struct bt_sco_state     sco;
	uint8_t  ssp_host_en;
	uint8_t  sc_host_en;
	uint8_t  last_ssp_slot;
	uint8_t  log_lines;
	uint32_t ssp_malformed;
	uint32_t ssp_order_warn;
	uint32_t reasm_overflow;
	uint32_t orphan_cont;
	uint32_t invalid_pb;
	uint32_t cfg_invalid;
	uint32_t l2_malformed;
	uint32_t l2_full;
};

static inline uint16_t
bt_ap_le16(const uint8_t *p)
{
	return (uint16_t)((unsigned)p[0] | ((unsigned)p[1] << 8));
}

static inline uint16_t
bt_ap_be16(const uint8_t *p)
{
	return (uint16_t)(((unsigned)p[0] << 8) | (unsigned)p[1]);
}

static inline uint32_t
bt_ap_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	    ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline void
bt_ap_put_le16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static inline void
bt_ap_put_be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)((v >> 8) & 0xffu);
	p[1] = (uint8_t)(v & 0xffu);
}

static inline void
bt_ap_put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)((v >> 24) & 0xffu);
	p[1] = (uint8_t)((v >> 16) & 0xffu);
	p[2] = (uint8_t)((v >> 8) & 0xffu);
	p[3] = (uint8_t)(v & 0xffu);
}

static inline void
bt_ap_reset(struct bt_airpods_state *ap)
{
	if (ap != NULL) {
		memset(ap, 0, sizeof(*ap));
		ap->sco.mic_gain = 10u;
		ap->sco.spk_gain = 10u;
	}
}

static inline unsigned
bt_ap_fmt_line(struct bt_airpods_state *ap, char *out, unsigned room,
    const char *tag, uint32_t a, uint32_t b, uint32_t c)
{
	int n;

	if (ap == NULL || out == NULL || room == 0u || ap->log_lines >= BT_AP_LOG_CAP) {
		return 0u;
	}
	if (room > BT_AP_LINE_MAX) {
		room = BT_AP_LINE_MAX;
	}
	n = snprintf(out, room, "VENICE-BT-AP: %s a=%u b=%u c=0x%x",
	    tag, a, b, c);
	if (n <= 0) {
		return 0u;
	}
	ap->log_lines++;
	if ((unsigned)n >= room) {
		out[room - 1u] = '\0';
		return room - 1u;
	}
	return (unsigned)n;
}

static inline int
bt_ap_find_ssp(const struct bt_airpods_state *ap, uint16_t handle)
{
	for (unsigned i = 0u; i < BT_AP_MAX_HANDLES; i++) {
		if (ap->ssp[i].active && ap->ssp[i].handle == handle) {
			return (int)i;
		}
	}
	return -1;
}

static inline struct bt_ssp_slot *
bt_ap_active_ssp_slot(struct bt_airpods_state *ap)
{
	if (ap->last_ssp_slot < BT_AP_MAX_HANDLES && ap->ssp[ap->last_ssp_slot].active) {
		return &ap->ssp[ap->last_ssp_slot];
	}
	for (unsigned i = 0u; i < BT_AP_MAX_HANDLES; i++) {
		if (ap->ssp[i].active) {
			ap->last_ssp_slot = (uint8_t)i;
			return &ap->ssp[i];
		}
	}
	return NULL;
}

static inline bool
bt_ap_has_any_l2_psm(const struct bt_airpods_state *ap, uint16_t psm)
{
	if (ap == NULL) {
		return false;
	}
	for (unsigned i = 0u; i < BT_AP_MAX_L2CAP; i++) {
		if (ap->l2[i].used && ap->l2[i].psm == psm) {
			return true;
		}
	}
	return false;
}

static inline void
bt_ap_forget_handle(struct bt_airpods_state *ap, uint16_t handle)
{
	bool avdtp_lost = false;
	bool aacp_lost = false;

	for (unsigned i = 0u; i < BT_AP_MAX_L2CAP; i++) {
		if (ap->l2[i].used && ap->l2[i].handle == handle) {
			if (ap->l2[i].psm == BT_PSM_AVDTP) {
				avdtp_lost = true;
			} else if (ap->l2[i].psm == BT_PSM_AACP) {
				aacp_lost = true;
			}
			ap->l2[i].used = false;
			ap->l2[i].state = BT_L2ST_FREE;
			ap->l2[i].role = BT_AVDTP_ROLE_NONE;
		}
	}
	for (unsigned i = 0u; i < BT_AP_MAX_REASM; i++) {
		if (ap->reasm[i].active && ap->reasm[i].handle == handle) {
			ap->reasm[i].active = false;
			ap->reasm[i].have = 0u;
		}
	}
	if (aacp_lost && !bt_ap_has_any_l2_psm(ap, BT_PSM_AACP)) {
		ap->aacp.has_handshake = false;
	}
	if (avdtp_lost) {
		ap->avdtp.state = BT_AVDTP_ST_IDLE;
		ap->avdtp.pending_valid = false;
		ap->avdtp.peer_pending_valid = false;
		ap->avdtp.sig_rx_active = false;
		ap->avdtp.sig_tx_active = false;
		ap->avdtp.cand_valid = false;
		ap->avdtp.codec = BT_AP_CODEC_NONE;
		ap->avdtp.sample_rate = 0u;
		ap->avdtp.channels = 0u;
		ap->avdtp.has_rx_seq = false;
	}
	if (ap->sco.acl_handle == handle && ap->sco.state != BT_SCO_ST_IDLE) {
		ap->sco.state = BT_SCO_ST_IDLE;
		ap->sco.sco_handle = 0u;
	}
}

/* ---------------- Pure RTP / SBC / AAC / AACP / HFP helpers ---------------- */

static inline unsigned
bt_ap_sbc_frame_len(const uint8_t hdr[4])
{
	static const uint8_t blocks_tbl[4] = { 4u, 8u, 12u, 16u };
	unsigned blocks, subbands, ch_mode, bitpool, nbits;

	if (hdr == NULL || hdr[0] != 0x9cu) {
		return 0u;
	}
	blocks = blocks_tbl[(hdr[1] >> 4) & 3u];
	ch_mode = (hdr[1] >> 2) & 3u;
	subbands = (hdr[1] & 1u) ? 8u : 4u;
	bitpool = hdr[2];
	if (bitpool < 2u || bitpool > 250u) {
		return 0u;
	}
	if (ch_mode == 0u || ch_mode == 1u) {
		/* Mono (0) or Dual Channel (1) */
		unsigned nch = (ch_mode == 0u) ? 1u : 2u;
		nbits = blocks * nch * bitpool;
		return 4u + (4u * subbands * nch) / 8u + (nbits + 7u) / 8u;
	}
	/* Stereo (2) or Joint Stereo (3) */
	nbits = ((ch_mode == 3u) ? subbands : 0u) + blocks * bitpool;
	return 4u + (4u * subbands * 2u) / 8u + (nbits + 7u) / 8u;
}

static inline bool
bt_ap_parse_rtp(const uint8_t *p, unsigned len, struct bt_rtp_info *out)
{
	unsigned off, cc, ext_words, pad_len;
	uint8_t v, pad, ext;

	if (p == NULL || out == NULL || len < 12u) {
		return false;
	}
	v = (p[0] >> 6) & 3u;
	pad = (p[0] >> 5) & 1u;
	ext = (p[0] >> 4) & 1u;
	cc = p[0] & 0x0fu;
	if (v != 2u) {
		return false;
	}
	off = 12u + 4u * cc;
	if (off > len) {
		return false;
	}
	if (ext != 0u) {
		if (len - off < 4u) {
			return false;
		}
		ext_words = bt_ap_be16(p + off + 2u);
		if (ext_words > (len - off - 4u) / 4u) {
			return false;
		}
		off += 4u + 4u * ext_words;
	}
	if (off >= len) {
		return false;
	}
	pad_len = 0u;
	if (pad != 0u) {
		pad_len = p[len - 1u];
		if (pad_len == 0u || pad_len > len - off) {
			return false;
		}
	}
	out->version = v;
	out->pt = p[1] & 0x7fu;
	out->marker = (p[1] >> 7) & 1u;
	out->cc = (uint8_t)cc;
	out->seq = bt_ap_be16(p + 2u);
	out->ts = bt_ap_be32(p + 4u);
	out->ssrc = bt_ap_be32(p + 8u);
	out->payload_off = off;
	out->payload_len = len - off - pad_len;
	return out->payload_len > 0u;
}

static inline bool
bt_ap_parse_sbc_media(const uint8_t *p, unsigned len, struct bt_sbc_media_info *out)
{
	uint8_t h;

	if (p == NULL || out == NULL || len < 2u) {
		return false;
	}
	h = p[0];
	out->fragmented = (h >> 7) & 1u;
	out->start = (h >> 6) & 1u;
	out->last = (h >> 5) & 1u;
	out->num_frames = h & 0x0fu;
	out->data_off = 1u;
	out->data_len = len - 1u;

	if (out->fragmented != 0u) {
		/* A2DP 1.3.2 §4.3.4: a fragment cannot be both start and last */
		if (out->start != 0u && out->last != 0u) {
			return false;
		}
		if (out->start != 0u && out->data_len >= 1u && p[1] != 0x9cu) {
			return false;
		}
		return out->data_len > 0u;
	}
	if (out->start != 0u || out->last != 0u || out->num_frames == 0u) {
		return false;
	}
	if (out->data_len < 4u || p[1] != 0x9cu) {
		return false;
	}
	return true;
}

static inline bool
bt_ap_parse_aac_media(const uint8_t *p, unsigned len, struct bt_aac_media_info *out)
{
	if (p == NULL || out == NULL || len == 0u) {
		return false;
	}
	out->data_off = 0u;
	out->data_len = len;
	out->latm_mux_flag = (p[0] >> 7) & 1u;
	return true;
}

/* Build an H4 ACL + L2CAP + RTP + SBC media packet. Returns total bytes or 0 on overflow/invalid. */
static inline unsigned
bt_ap_build_acl_rtp_sbc(uint16_t handle, uint16_t dst_cid, uint16_t seq, uint32_t ts, uint32_t ssrc,
    uint8_t num_frames, const uint8_t *sbc, unsigned sbc_len, uint8_t *out, unsigned room)
{
	unsigned rtp_len, l2_len, pkt_len;

	if (handle > 0x0effu || handle == 0x2edcu || dst_cid < 0x40u ||
	    sbc == NULL || sbc_len < 4u || sbc[0] != 0x9cu ||
	    num_frames == 0u || num_frames > 15u || out == NULL) {
		return 0u;
	}
	if (sbc_len > 1024u) {
		return 0u;
	}
	rtp_len = 12u + 1u + sbc_len;
	l2_len = rtp_len;
	pkt_len = 5u + 4u + l2_len;
	if (pkt_len > room) {
		return 0u;
	}
	out[0] = BT_H4_ACL;
	bt_ap_put_le16(out + 1u, (uint16_t)((handle & 0x0fffu) | (0x02u << 12)));
	bt_ap_put_le16(out + 3u, (uint16_t)(4u + l2_len));
	bt_ap_put_le16(out + 5u, (uint16_t)l2_len);
	bt_ap_put_le16(out + 7u, dst_cid);
	/* RTP header (V=2, PT=96) */
	out[9] = 0x80u;
	out[10] = 96u;
	bt_ap_put_be16(out + 11u, seq);
	bt_ap_put_be32(out + 13u, ts);
	bt_ap_put_be32(out + 17u, ssrc);
	/* SBC media payload header */
	out[21] = num_frames & 0x0fu;
	memcpy(out + 22u, sbc, sbc_len);
	return pkt_len;
}

/* Build an H4 ACL + L2CAP + RTP + AAC-LC media packet. Returns total bytes or 0 on overflow/invalid. */
static inline unsigned
bt_ap_build_acl_rtp_aac(uint16_t handle, uint16_t dst_cid, uint16_t seq, uint32_t ts, uint32_t ssrc,
    bool marker, const uint8_t *aac, unsigned aac_len, uint8_t *out, unsigned room)
{
	unsigned rtp_len, pkt_len;

	if (handle > 0x0effu || handle == 0x2edcu || dst_cid < 0x40u ||
	    aac == NULL || aac_len == 0u || aac_len > 1024u || out == NULL) {
		return 0u;
	}
	rtp_len = 12u + aac_len;
	pkt_len = 5u + 4u + rtp_len;
	if (pkt_len > room) {
		return 0u;
	}
	out[0] = BT_H4_ACL;
	bt_ap_put_le16(out + 1u, (uint16_t)((handle & 0x0fffu) | (0x02u << 12)));
	bt_ap_put_le16(out + 3u, (uint16_t)(4u + rtp_len));
	bt_ap_put_le16(out + 5u, (uint16_t)rtp_len);
	bt_ap_put_le16(out + 7u, dst_cid);
	/* RTP header (V=2, PT=96 + optional marker) */
	out[9] = 0x80u;
	out[10] = (uint8_t)((marker ? 0x80u : 0x00u) | 96u);
	bt_ap_put_be16(out + 11u, seq);
	bt_ap_put_be32(out + 13u, ts);
	bt_ap_put_be32(out + 17u, ssrc);
	memcpy(out + 21u, aac, aac_len);
	return pkt_len;
}

/* Build a standard Apple AACP frame (04 00 04 00 <opcode LE16> <payload>) over H4 ACL+L2CAP. */
static inline unsigned
bt_ap_build_aacp_frame(uint16_t handle, uint16_t dst_cid, uint16_t opcode,
    const uint8_t *payload, unsigned plen, uint8_t *out, unsigned room)
{
	unsigned l2_len, pkt_len;

	if (handle > 0x0effu || handle == 0x2edcu || dst_cid < 0x40u || out == NULL) {
		return 0u;
	}
	if (plen > 0u && payload == NULL) {
		return 0u;
	}
	if (plen > 1018u) {
		return 0u;
	}
	l2_len = 6u + plen;
	pkt_len = 5u + 4u + l2_len;
	if (pkt_len > room) {
		return 0u;
	}
	out[0] = BT_H4_ACL;
	bt_ap_put_le16(out + 1u, (uint16_t)((handle & 0x0fffu) | (0x02u << 12)));
	bt_ap_put_le16(out + 3u, (uint16_t)(4u + l2_len));
	bt_ap_put_le16(out + 5u, (uint16_t)l2_len);
	bt_ap_put_le16(out + 7u, dst_cid);
	out[9] = 0x04u;
	out[10] = 0x00u;
	out[11] = 0x04u;
	out[12] = 0x00u;
	bt_ap_put_le16(out + 13u, opcode);
	if (plen > 0u) {
		memcpy(out + 15u, payload, plen);
	}
	return pkt_len;
}

/* Build HCI_Enhanced_Setup_Synchronous_Connection (0x043d, 63 B) for CVSD or mSBC over HCI. */
static inline unsigned
bt_ap_build_sco_setup_cmd(uint16_t acl_handle, uint8_t codec, uint8_t *out, unsigned room)
{
	uint8_t tx_bw[4], rx_bw[4];
	uint8_t air_fmt, pkt_type_lo;

	if (acl_handle > 0x0effu || acl_handle == 0x2edcu || out == NULL || room < 63u) {
		return 0u;
	}
	if (codec != BT_HFP_CODEC_CVSD && codec != BT_HFP_CODEC_MSBC) {
		return 0u;
	}
	memset(out, 0, 63u);
	out[0] = BT_H4_COMMAND;
	bt_ap_put_le16(out + 1u, 0x043du);
	out[3] = 59u;
	bt_ap_put_le16(out + 4u, acl_handle & 0x0fffu);
	/* 8000 bytes/sec = 0x00001f40 */
	tx_bw[0] = 0x40u; tx_bw[1] = 0x1fu; tx_bw[2] = 0x00u; tx_bw[3] = 0x00u;
	rx_bw[0] = 0x40u; rx_bw[1] = 0x1fu; rx_bw[2] = 0x00u; rx_bw[3] = 0x00u;
	memcpy(out + 6u, tx_bw, 4u);
	memcpy(out + 10u, rx_bw, 4u);
	if (codec == BT_HFP_CODEC_MSBC) {
		air_fmt = 0x03u;       /* Transparent data for mSBC */
		pkt_type_lo = 0x80u;   /* Standard eSCO mask 0x0380 (T2/T1) */
	} else {
		air_fmt = 0x02u;       /* CVSD */
		pkt_type_lo = 0x80u;
	}
	/* Transmit/Receive Coding Format (5 B each at offsets 14 and 19) */
	out[14] = air_fmt;
	out[19] = air_fmt;
	/* Transmit/Receive Codec Frame Size (LE16, offsets 24 and 26): 60 B */
	bt_ap_put_le16(out + 24u, 60u);
	bt_ap_put_le16(out + 26u, 60u);
	/* Input/Output Bandwidth (32-bit, offsets 28 and 32): 16 kB/s (CVSD 8k*2) or 32 kB/s (mSBC 16k*2) */
	{
		uint32_t pcm_bw = (codec == BT_HFP_CODEC_MSBC) ? 32000u : 16000u;
		out[28] = (uint8_t)(pcm_bw & 0xffu);
		out[29] = (uint8_t)((pcm_bw >> 8) & 0xffu);
		out[32] = out[28];
		out[33] = out[29];
	}
	/* Input/Output Coding Format (5 B each, offsets 36 and 41): linear PCM = 0x04 */
	out[36] = 0x04u;
	out[41] = 0x04u;
	/* Input/Output Coded Data Size (offsets 46 and 48): 16-bit */
	bt_ap_put_le16(out + 46u, 16u);
	bt_ap_put_le16(out + 48u, 16u);
	/* Input/Output PCM Data Format (offsets 50, 51): 2's complement = 0x02 */
	out[50] = 0x02u;
	out[51] = 0x02u;
	/* Data Path (offsets 54, 55): 0x00 = HCI transport */
	out[54] = 0x00u;
	out[55] = 0x00u;
	/* Transport Unit Size (offsets 56, 57): 0 */
	/* Max Latency (offset 58..59): 13 ms for mSBC (T2), 10 ms for CVSD (S3) */
	bt_ap_put_le16(out + 58u, (codec == BT_HFP_CODEC_MSBC) ? 13u : 10u);
	/* Packet Type (offset 60..61): 0x0380 (CVSD/mSBC eSCO baseline, EV3/2-EV3) */
	out[60] = pkt_type_lo;
	out[61] = 0x03u;
	/* Retransmission Effort (offset 62): 0x02 = link quality */
	out[62] = 0x02u;
	return 63u;
}

/* Build HCI_Disconnect (0x0406, 7 B) for an active SCO handle. */
static inline unsigned
bt_ap_build_sco_disc_cmd(uint16_t sco_handle, uint8_t reason, uint8_t *out, unsigned room)
{
	if (sco_handle > 0x0effu || sco_handle == 0x2edcu || out == NULL || room < 7u) {
		return 0u;
	}
	out[0] = BT_H4_COMMAND;
	bt_ap_put_le16(out + 1u, 0x0406u);
	out[3] = 3u;
	bt_ap_put_le16(out + 4u, sco_handle & 0x0fffu);
	out[6] = (reason == 0u) ? 0x13u : reason;
	return 7u;
}

/* ---------------- TX Command Observer (SSP + HFP/SCO) ---------------- */

static inline unsigned
bt_ap_observe_cmd(struct bt_airpods_state *ap, const uint8_t *cmd, unsigned len,
    char *out_line, unsigned room)
{
	uint16_t op;
	struct bt_ssp_slot *sl;

	if (ap == NULL || cmd == NULL || len < 4u || cmd[0] != BT_H4_COMMAND) {
		return 0u;
	}
	if (len != 4u + (unsigned)cmd[3]) {
		return 0u;
	}
	op = bt_opcode(cmd, len);
	switch (op) {
	case 0x0c03u:
		bt_ap_reset(ap);
		return 0u;
	case 0x0c56u:
		if (len != 5u) {
			ap->ssp_malformed++;
			return 0u;
		}
		ap->ssp_host_en = cmd[4] & 1u;
		return 0u;
	case 0x0c7au:
		if (len != 5u) {
			ap->ssp_malformed++;
			return 0u;
		}
		ap->sc_host_en = cmd[4] & 1u;
		return 0u;
	case 0x042bu: /* IO_Capability_Request_Reply */
		if (len != 13u) { ap->ssp_malformed++; return 0u; }
		sl = bt_ap_active_ssp_slot(ap);
		if (sl != NULL) {
			sl->io_cap_tx = cmd[10];
			sl->oob_tx = cmd[11];
			sl->auth_req_tx = cmd[12];
			if (ap->ssp_host_en) sl->flags |= BT_SSP_FLAG_SSP_HOST;
			if (ap->sc_host_en) sl->flags |= BT_SSP_FLAG_SC_HOST;
			if (sl->state < BT_SSP_IO_REQ) sl->state = BT_SSP_IO_REQ;
			return bt_ap_fmt_line(ap, out_line, room, "ssp-io-tx",
			    sl->handle, sl->io_cap_tx, sl->auth_req_tx);
		}
		return 0u;
	case 0x042cu: /* User_Confirmation_Request_Reply */
		if (len != 10u) { ap->ssp_malformed++; return 0u; }
		sl = bt_ap_active_ssp_slot(ap);
		if (sl != NULL && sl->state < BT_SSP_REPLY_SENT) sl->state = BT_SSP_REPLY_SENT;
		return 0u;
	case 0x042eu: /* User_Passkey_Request_Reply */
		if (len != 14u) { ap->ssp_malformed++; return 0u; }
		sl = bt_ap_active_ssp_slot(ap);
		if (sl != NULL && sl->state < BT_SSP_REPLY_SENT) sl->state = BT_SSP_REPLY_SENT;
		return 0u;
	case 0x0430u: /* Remote_OOB_Data_Request_Reply */
		if (len != 42u) { ap->ssp_malformed++; return 0u; }
		sl = bt_ap_active_ssp_slot(ap);
		if (sl != NULL && sl->state < BT_SSP_REPLY_SENT) sl->state = BT_SSP_REPLY_SENT;
		return 0u;
	case 0x0445u: /* Remote_OOB_Extended_Data_Request_Reply (SC) */
		if (len != 74u) { ap->ssp_malformed++; return 0u; }
		sl = bt_ap_active_ssp_slot(ap);
		if (sl != NULL && sl->state < BT_SSP_REPLY_SENT) sl->state = BT_SSP_REPLY_SENT;
		return 0u;
	case 0x042du: /* User_Confirmation_Request_Negative_Reply */
	case 0x042fu: /* User_Passkey_Request_Negative_Reply */
	case 0x0433u: /* Remote_OOB_Data_Request_Negative_Reply */
		if (len != 10u) { ap->ssp_malformed++; return 0u; }
		sl = bt_ap_active_ssp_slot(ap);
		if (sl != NULL) {
			sl->state = BT_SSP_FAILED;
			sl->last_err = 0x05u;
			return bt_ap_fmt_line(ap, out_line, room, "ssp-neg", sl->handle, op, 0x05u);
		}
		return 0u;
	case 0x0434u: /* IO_Capability_Request_Negative_Reply */
		if (len != 11u) { ap->ssp_malformed++; return 0u; }
		sl = bt_ap_active_ssp_slot(ap);
		if (sl != NULL) {
			sl->state = BT_SSP_FAILED;
			sl->last_err = cmd[10];
			return bt_ap_fmt_line(ap, out_line, room, "ssp-io-neg", sl->handle, cmd[10], op);
		}
		return 0u;
	case 0x040bu: /* Link_Key_Request_Reply (do not copy key bytes!) */
		if (len != 26u) { ap->ssp_malformed++; return 0u; }
		sl = bt_ap_active_ssp_slot(ap);
		if (sl != NULL) {
			sl->link_key_seen = true;
			sl->flags |= BT_SSP_FLAG_LINK_KEY;
			if (sl->state < BT_SSP_LINK_KEY) sl->state = BT_SSP_LINK_KEY;
		}
		return 0u;
	case 0x040cu: /* Link_Key_Request_Negative_Reply */
		if (len != 10u) { ap->ssp_malformed++; return 0u; }
		return 0u;
	case 0x043du: /* Enhanced_Setup_Synchronous_Connection */
		if (len != 63u) { ap->sco.malformed++; return 0u; }
		ap->sco.acl_handle = bt_ap_le16(cmd + 4u) & 0x0fffu;
		ap->sco.codec = (cmd[14] == 0x03u || cmd[14] == 0x05u) ? BT_HFP_CODEC_MSBC : BT_HFP_CODEC_CVSD;
		ap->sco.path_in = cmd[54];
		ap->sco.path_out = cmd[55];
		ap->sco.state = BT_SCO_ST_SETUP_PENDING;
		return bt_ap_fmt_line(ap, out_line, room, "sco-setup",
		    ap->sco.acl_handle, ap->sco.codec, ((uint32_t)cmd[54] << 8) | cmd[55]);
	case 0x043eu: /* Enhanced_Accept_Synchronous_Connection_Request */
		if (len != 67u) { ap->sco.malformed++; return 0u; }
		ap->sco.codec = (cmd[18] == 0x03u || cmd[18] == 0x05u) ? BT_HFP_CODEC_MSBC : BT_HFP_CODEC_CVSD;
		ap->sco.path_in = cmd[58];
		ap->sco.path_out = cmd[59];
		ap->sco.state = BT_SCO_ST_SETUP_PENDING;
		return 0u;
	case 0x0428u: /* Setup_Synchronous_Connection */
		if (len != 21u) { ap->sco.malformed++; return 0u; }
		ap->sco.acl_handle = bt_ap_le16(cmd + 4u) & 0x0fffu;
		ap->sco.codec = BT_HFP_CODEC_CVSD;
		ap->sco.state = BT_SCO_ST_SETUP_PENDING;
		return 0u;
	case 0x0429u: /* Accept_Synchronous_Connection_Request */
		if (len != 25u) { ap->sco.malformed++; return 0u; }
		ap->sco.codec = BT_HFP_CODEC_CVSD;
		ap->sco.state = BT_SCO_ST_SETUP_PENDING;
		return 0u;
	case 0x042au: /* Reject_Synchronous_Connection_Request */
		if (len != 11u) { ap->sco.malformed++; return 0u; }
		ap->sco.state = BT_SCO_ST_IDLE;
		ap->sco.last_err = cmd[10];
		return 0u;
	case 0x0406u: /* Disconnect (track if targeting active SCO handle) */
		if (len == 7u && ap->sco.state == BT_SCO_ST_CONNECTED &&
		    (bt_ap_le16(cmd + 4u) & 0x0fffu) == ap->sco.sco_handle) {
			ap->sco.state = BT_SCO_ST_DISCONNECTING;
		}
		return 0u;
	default:
		return 0u;
	}
}

/* ---------------- RX Event Observer (Conn / SSP / Enc / SCO) ---------------- */

static inline unsigned
bt_ap_observe_evt(struct bt_airpods_state *ap, const uint8_t *ev, unsigned len,
    char *out_line, unsigned room)
{
	uint8_t code;
	struct bt_ssp_slot *sl;

	if (ap == NULL || ev == NULL || len < 3u || ev[0] != BT_H4_EVENT ||
	    len != 3u + (unsigned)ev[2]) {
		return 0u;
	}
	code = ev[1];
	switch (code) {
	case 0x03u: { /* Connection_Complete */
		uint16_t raw_h, h;
		uint8_t st, ltype;
		int idx;

		if (len != 14u) { ap->ssp_malformed++; return 0u; }
		st = ev[3];
		raw_h = bt_ap_le16(ev + 4u);
		h = raw_h & 0x0fffu;
		ltype = ev[12];
		if (h > 0x0effu || raw_h == 0x2edcu) {
			return 0u;
		}
		if (ltype == 0x00u || ltype == 0x02u) {
			if (st == 0x00u) {
				ap->sco.sco_handle = h;
				ap->sco.state = BT_SCO_ST_CONNECTED;
				ap->sco.setup_ok++;
			} else {
				ap->sco.state = BT_SCO_ST_IDLE;
				ap->sco.last_err = st;
				ap->sco.setup_fail++;
			}
			return bt_ap_fmt_line(ap, out_line, room, "sco-cc", h, ltype, st);
		}
		if (ltype != 0x01u || st != 0x00u) {
			return 0u;
		}
		bt_ap_forget_handle(ap, h);
		idx = bt_ap_find_ssp(ap, h);
		if (idx < 0) {
			for (unsigned i = 0u; i < BT_AP_MAX_HANDLES; i++) {
				if (!ap->ssp[i].active) { idx = (int)i; break; }
			}
			if (idx < 0) {
				idx = 0;
				bt_ap_forget_handle(ap, ap->ssp[0].handle);
			}
		}
		memset(&ap->ssp[idx], 0, sizeof(ap->ssp[idx]));
		ap->ssp[idx].handle = h;
		ap->ssp[idx].state = BT_SSP_CONN_UP;
		ap->ssp[idx].active = true;
		if (ap->ssp_host_en) ap->ssp[idx].flags |= BT_SSP_FLAG_SSP_HOST;
		if (ap->sc_host_en) ap->ssp[idx].flags |= BT_SSP_FLAG_SC_HOST;
		ap->last_ssp_slot = (uint8_t)idx;
		return bt_ap_fmt_line(ap, out_line, room, "acl-up", h, ap->ssp_host_en, ap->sc_host_en);
	}
	case 0x05u: { /* Disconnection_Complete */
		uint16_t h;
		int idx;

		if (len != 7u) { return 0u; }
		if (ev[3] != 0x00u) { return 0u; }
		h = bt_ap_le16(ev + 4u) & 0x0fffu;
		if (ap->sco.state != BT_SCO_ST_IDLE && ap->sco.sco_handle == h) {
			ap->sco.state = BT_SCO_ST_IDLE;
			ap->sco.sco_handle = 0u;
			ap->sco.last_err = ev[6];
			return bt_ap_fmt_line(ap, out_line, room, "sco-down", h, ev[6], ap->sco.tx_pkts);
		}
		bt_ap_forget_handle(ap, h);
		idx = bt_ap_find_ssp(ap, h);
		if (idx >= 0) {
			memset(&ap->ssp[idx], 0, sizeof(ap->ssp[idx]));
		}
		return 0u;
	}
	case 0x2cu: { /* Synchronous_Connection_Complete */
		uint16_t h;

		if (len != 20u) { ap->sco.malformed++; return 0u; }
		h = bt_ap_le16(ev + 4u) & 0x0fffu;
		if (ev[3] == 0x00u && h <= 0x0effu) {
			ap->sco.sco_handle = h;
			ap->sco.state = BT_SCO_ST_CONNECTED;
			ap->sco.setup_ok++;
			if (ev[18] == 0x03u) ap->sco.codec = BT_HFP_CODEC_MSBC;
			else if (ev[18] == 0x02u) ap->sco.codec = BT_HFP_CODEC_CVSD;
		} else {
			ap->sco.state = BT_SCO_ST_IDLE;
			ap->sco.last_err = ev[3];
			ap->sco.setup_fail++;
		}
		return bt_ap_fmt_line(ap, out_line, room, "sco-sync", h, ap->sco.codec, ev[3]);
	}
	case 0x31u: /* IO_Capability_Request */
		if (len != 9u) { ap->ssp_malformed++; return 0u; }
		sl = bt_ap_active_ssp_slot(ap);
		if (sl != NULL && sl->state < BT_SSP_IO_REQ) sl->state = BT_SSP_IO_REQ;
		return 0u;
	case 0x32u: /* IO_Capability_Response */
		if (len != 12u) { ap->ssp_malformed++; return 0u; }
		sl = bt_ap_active_ssp_slot(ap);
		if (sl != NULL) {
			sl->io_cap_rx = ev[9];
			sl->oob_rx = ev[10];
			sl->auth_req_rx = ev[11];
			if (sl->state < BT_SSP_IO_RSP) sl->state = BT_SSP_IO_RSP;
			return bt_ap_fmt_line(ap, out_line, room, "ssp-io-rx",
			    sl->handle, sl->io_cap_rx, sl->auth_req_rx);
		}
		return 0u;
	case 0x33u: /* User_Confirmation_Request */
		if (len != 13u) { ap->ssp_malformed++; return 0u; }
		sl = bt_ap_active_ssp_slot(ap);
		if (sl != NULL) {
			sl->flags |= BT_SSP_FLAG_NUMERIC;
			if (sl->state < BT_SSP_CONFIRM_WAIT) sl->state = BT_SSP_CONFIRM_WAIT;
		}
		return 0u;
	case 0x34u: /* User_Passkey_Request */
	case 0x35u: /* Remote_OOB_Data_Request */
		if (len != 9u) { ap->ssp_malformed++; return 0u; }
		sl = bt_ap_active_ssp_slot(ap);
		if (sl != NULL && sl->state < BT_SSP_CONFIRM_WAIT) sl->state = BT_SSP_CONFIRM_WAIT;
		return 0u;
	case 0x3bu: /* User_Passkey_Notification */
		if (len != 13u) { ap->ssp_malformed++; return 0u; }
		sl = bt_ap_active_ssp_slot(ap);
		if (sl != NULL) sl->flags |= BT_SSP_FLAG_NUMERIC;
		return 0u;
	case 0x3cu: /* Keypress_Notification */
		if (len != 10u) { ap->ssp_malformed++; return 0u; }
		return 0u;
	case 0x36u: /* Simple_Pairing_Complete */
		if (len != 10u) { ap->ssp_malformed++; return 0u; }
		sl = bt_ap_active_ssp_slot(ap);
		if (sl != NULL) {
			if (ev[3] == 0x00u) {
				sl->sp_complete_seen = true;
				if (sl->state < BT_SSP_COMPLETE_OK) sl->state = BT_SSP_COMPLETE_OK;
			} else {
				sl->state = BT_SSP_FAILED;
				sl->last_err = ev[3];
			}
			return bt_ap_fmt_line(ap, out_line, room, "ssp-done", sl->handle, sl->state, ev[3]);
		}
		return 0u;
	case 0x17u: /* Link_Key_Request */
		if (len != 9u) { ap->ssp_malformed++; return 0u; }
		sl = bt_ap_active_ssp_slot(ap);
		if (sl != NULL) sl->link_key_seen = true;
		return 0u;
	case 0x18u: /* Link_Key_Notification (never store key bytes!) */
		if (len != 26u) { ap->ssp_malformed++; return 0u; }
		sl = bt_ap_active_ssp_slot(ap);
		if (sl != NULL) {
			sl->link_key_seen = true;
			sl->key_type = ev[25];
			sl->flags |= BT_SSP_FLAG_LINK_KEY;
			if (sl->state < BT_SSP_LINK_KEY) sl->state = BT_SSP_LINK_KEY;
		}
		return 0u;
	case 0x06u: { /* Authentication_Complete */
		uint16_t h;
		int idx;

		if (len != 6u) { ap->ssp_malformed++; return 0u; }
		h = bt_ap_le16(ev + 4u) & 0x0fffu;
		idx = bt_ap_find_ssp(ap, h);
		if (idx >= 0) {
			sl = &ap->ssp[idx];
			if (ev[3] == 0x00u) {
				if (!sl->sp_complete_seen && !sl->link_key_seen) {
					ap->ssp_order_warn++;
				}
				if (sl->state < BT_SSP_AUTH_OK) sl->state = BT_SSP_AUTH_OK;
			} else {
				sl->state = BT_SSP_FAILED;
				sl->last_err = ev[3];
			}
			return bt_ap_fmt_line(ap, out_line, room, "auth", h, sl->state, ev[3]);
		}
		return 0u;
	}
	case 0x08u: { /* Encryption_Change */
		uint16_t h;
		int idx;

		if (len != 7u) { ap->ssp_malformed++; return 0u; }
		h = bt_ap_le16(ev + 4u) & 0x0fffu;
		idx = bt_ap_find_ssp(ap, h);
		if (idx >= 0) {
			sl = &ap->ssp[idx];
			if (ev[3] == 0x00u && ev[6] != 0x00u) {
				sl->enc_mode = (ev[6] >= 2u) ? 2u : 1u;
				sl->flags |= BT_SSP_FLAG_ENC_ON;
				if (ev[6] >= 2u) sl->flags |= BT_SSP_FLAG_SC_ENC;
				sl->state = BT_SSP_ENCRYPTED;
			} else if (ev[3] == 0x00u) {
				sl->enc_mode = 0u;
				sl->flags &= (uint8_t)~(BT_SSP_FLAG_ENC_ON | BT_SSP_FLAG_SC_ENC);
			} else {
				sl->state = BT_SSP_FAILED;
				sl->last_err = ev[3];
			}
			return bt_ap_fmt_line(ap, out_line, room, "enc", h, ev[6], ev[3]);
		}
		return 0u;
	}
	case 0x59u: { /* Encryption_Change_V2 */
		uint16_t h;
		int idx;

		if (len != 8u) { ap->ssp_malformed++; return 0u; }
		h = bt_ap_le16(ev + 4u) & 0x0fffu;
		idx = bt_ap_find_ssp(ap, h);
		if (idx >= 0) {
			sl = &ap->ssp[idx];
			if (ev[3] == 0x00u && ev[6] != 0x00u) {
				sl->enc_mode = (ev[6] >= 2u) ? 2u : 1u;
				sl->flags |= BT_SSP_FLAG_ENC_ON;
				if (ev[6] >= 2u) sl->flags |= BT_SSP_FLAG_SC_ENC;
				sl->state = BT_SSP_ENCRYPTED;
			} else if (ev[3] != 0x00u) {
				sl->state = BT_SSP_FAILED;
				sl->last_err = ev[3];
			}
			return bt_ap_fmt_line(ap, out_line, room, "enc2", h, ev[6], ev[3]);
		}
		return 0u;
	}
	case 0x30u: { /* Encryption_Key_Refresh_Complete */
		uint16_t h;
		int idx;

		if (len != 6u) { ap->ssp_malformed++; return 0u; }
		h = bt_ap_le16(ev + 4u) & 0x0fffu;
		idx = bt_ap_find_ssp(ap, h);
		if (idx >= 0 && ev[3] != 0x00u) {
			ap->ssp[idx].state = BT_SSP_FAILED;
			ap->ssp[idx].last_err = ev[3];
		}
		return 0u;
	}
	default:
		return 0u;
	}
}

/* ---------------- L2CAP Signaling / AACP / AVDTP / A2DP ---------------- */

static inline uint32_t
bt_ap_sbc_sample_rate(uint8_t b0)
{
	unsigned m = (b0 >> 4) & 0x0fu;
	if (m & 1u) return 48000u;
	if (m & 2u) return 44100u;
	if (m & 4u) return 32000u;
	if (m & 8u) return 16000u;
	return 0u;
}

static inline uint8_t
bt_ap_sbc_channels(uint8_t b0)
{
	unsigned m = b0 & 0x0fu;
	return (m & 0x07u) ? 2u : ((m & 0x08u) ? 1u : 0u);
}

static inline uint32_t
bt_ap_aac_sample_rate(uint16_t freq12)
{
	if (freq12 & 0x008u) return 48000u;
	if (freq12 & 0x010u) return 44100u;
	if (freq12 & 0x020u) return 32000u;
	if (freq12 & 0x040u) return 24000u;
	if (freq12 & 0x080u) return 22050u;
	if (freq12 & 0x100u) return 16000u;
	if (freq12 & 0x200u) return 12000u;
	if (freq12 & 0x400u) return 11025u;
	if (freq12 & 0x800u) return 8000u;
	return 0u;
}

static inline void
bt_ap_parse_avdtp_config_caps(struct bt_avdtp_state *av, const uint8_t *p, unsigned len)
{
	unsigned off = 0u;

	while (off + 2u <= len) {
		uint8_t cat = p[off];
		uint8_t losc = p[off + 1u];
		if (losc > len - (off + 2u)) {
			av->sig_malformed++;
			return;
		}
		if (cat == 0x07u && losc >= 2u) {
			const uint8_t *c = p + off + 2u;
			uint8_t media_type = (c[0] >> 4) & 0x0fu;
			uint8_t codec = c[1];
			if (media_type == 0x00u) {
				if (codec == 0x00u && losc == 6u) {
					uint8_t min_bp = c[4];
					uint8_t max_bp = c[5];
					uint32_t sr = bt_ap_sbc_sample_rate(c[2]);
					uint8_t ch = bt_ap_sbc_channels(c[2]);
					if (sr == 0u || ch == 0u || min_bp < 2u || max_bp > 250u || min_bp > max_bp) {
						av->sig_malformed++;
					} else {
						av->cand_valid = true;
						av->cand_codec = BT_AP_CODEC_SBC;
						av->cand_sample_rate = sr;
						av->cand_channels = ch;
						av->sbc_min_bp = min_bp;
						av->sbc_max_bp = max_bp;
					}
				} else if (codec == 0x02u && losc == 8u) {
					uint16_t freq12 = (uint16_t)(((unsigned)c[3] << 4) | ((c[4] >> 4) & 0x0fu));
					uint8_t ch_bits = (c[4] >> 2) & 0x03u;
					uint32_t sr = bt_ap_aac_sample_rate(freq12);
					uint8_t ch = (ch_bits & 1u) ? 2u : ((ch_bits & 2u) ? 1u : 0u);
					if (sr == 0u || ch == 0u) {
						av->sig_malformed++;
					} else {
						av->cand_valid = true;
						av->cand_codec = BT_AP_CODEC_AAC_LC;
						av->aac_obj_type = c[2];
						av->cand_sample_rate = sr;
						av->cand_channels = ch;
						av->aac_vbr = (c[5] >> 7) & 1u;
						av->aac_bitrate = (((uint32_t)c[5] & 0x7fu) << 16) |
						    ((uint32_t)c[6] << 8) | (uint32_t)c[7];
					}
				} else if (codec == 0xffu) {
					av->cand_valid = true;
					av->cand_codec = BT_AP_CODEC_VENDOR;
					av->cand_sample_rate = 0u;
					av->cand_channels = 0u;
				}
			}
		}
		off += 2u + losc;
	}
}

static inline unsigned
bt_ap_handle_avdtp_sig_msg(struct bt_airpods_state *ap, bool tx, uint8_t txn, uint8_t msg_type,
    uint8_t sig_id, const uint8_t *params, unsigned plen, char *out_line, unsigned room)
{
	struct bt_avdtp_state *av = &ap->avdtp;
	bool *pend_valid;
	uint8_t *pend_txn;
	uint8_t *pend_sig;

	if (msg_type == 0x00u) {
		av->sig_cmds++;
		if (tx) {
			av->pending_valid = true;
			av->pending_txn = txn;
			av->pending_sig = sig_id;
		} else {
			av->peer_pending_valid = true;
			av->peer_pending_txn = txn;
			av->peer_pending_sig = sig_id;
		}
		if (sig_id == BT_AVDTP_SIG_SET_CONFIG && plen >= 2u) {
			av->cand_valid = false;
			av->acp_seid = (params[0] >> 2) & 0x3fu;
			av->int_seid = (params[1] >> 2) & 0x3fu;
			bt_ap_parse_avdtp_config_caps(av, params + 2u, plen - 2u);
		} else if (sig_id == BT_AVDTP_SIG_RECONFIGURE && plen >= 1u) {
			av->cand_valid = false;
			av->acp_seid = (params[0] >> 2) & 0x3fu;
			bt_ap_parse_avdtp_config_caps(av, params + 1u, plen - 1u);
		} else if (sig_id == BT_AVDTP_SIG_ABORT) {
			av->state = BT_AVDTP_ST_ABORTING;
		}
		return 0u;
	}
	/* Responses (!tx from peer answer Host's pending_*; tx from Host answer peer_pending_*) */
	pend_valid = tx ? &av->peer_pending_valid : &av->pending_valid;
	pend_txn   = tx ? &av->peer_pending_txn   : &av->pending_txn;
	pend_sig   = tx ? &av->peer_pending_sig   : &av->pending_sig;
	if (msg_type == 0x01u) {
		av->sig_gen_rej++;
		if (*pend_valid && *pend_txn == txn) {
			*pend_valid = false;
		}
		return 0u;
	}
	if (msg_type == 0x03u) {
		av->sig_rejects++;
		av->last_err = (plen > 0u) ? params[plen - 1u] : 0xffu;
		if (*pend_valid && *pend_txn == txn && *pend_sig == sig_id) {
			*pend_valid = false;
		}
		if (sig_id == BT_AVDTP_SIG_SET_CONFIG || sig_id == BT_AVDTP_SIG_RECONFIGURE) {
			av->cand_valid = false;
		}
		return bt_ap_fmt_line(ap, out_line, room, "avdtp-rej", sig_id, av->state, av->last_err);
	}
	/* RESPONSE_ACCEPT (0x02): require matching pending transaction in the opposite direction */
	if (!*pend_valid || *pend_txn != txn || *pend_sig != sig_id) {
		av->sig_malformed++;
		return 0u;
	}
	*pend_valid = false;
	av->sig_accepts++;
	switch (sig_id) {
	case BT_AVDTP_SIG_DISCOVER:
		if (av->state < BT_AVDTP_ST_DISCOVERED) av->state = BT_AVDTP_ST_DISCOVERED;
		break;
	case BT_AVDTP_SIG_SET_CONFIG:
	case BT_AVDTP_SIG_RECONFIGURE:
		if (av->cand_valid) {
			av->codec = av->cand_codec;
			av->sample_rate = av->cand_sample_rate;
			av->channels = av->cand_channels;
			av->cand_valid = false;
		}
		if (sig_id == BT_AVDTP_SIG_SET_CONFIG) {
			av->state = BT_AVDTP_ST_CONFIGURED;
		}
		return bt_ap_fmt_line(ap, out_line, room, "avdtp-cfg",
		    av->codec, av->sample_rate, av->channels);
	case BT_AVDTP_SIG_OPEN:
		av->state = BT_AVDTP_ST_OPEN;
		return bt_ap_fmt_line(ap, out_line, room, "avdtp-open",
		    av->acp_seid, av->codec, av->state);
	case BT_AVDTP_SIG_START:
		av->state = BT_AVDTP_ST_STREAMING;
		av->has_rx_seq = false;
		return bt_ap_fmt_line(ap, out_line, room, "avdtp-start",
		    av->codec, av->sample_rate, av->state);
	case BT_AVDTP_SIG_SUSPEND:
		av->state = BT_AVDTP_ST_SUSPENDED;
		return bt_ap_fmt_line(ap, out_line, room, "avdtp-susp", av->acp_seid, av->state, 0u);
	case BT_AVDTP_SIG_CLOSE:
	case BT_AVDTP_SIG_ABORT:
		av->state = BT_AVDTP_ST_IDLE;
		av->has_rx_seq = false;
		return bt_ap_fmt_line(ap, out_line, room, "avdtp-idle", sig_id, av->state, 0u);
	default:
		break;
	}
	return 0u;
}

static inline unsigned
bt_ap_handle_avdtp_sig(struct bt_airpods_state *ap, bool tx, const uint8_t *p, unsigned len,
    char *out_line, unsigned room)
{
	struct bt_avdtp_state *av = &ap->avdtp;
	bool *act     = tx ? &av->sig_tx_active : &av->sig_rx_active;
	uint8_t *stxn = tx ? &av->sig_tx_txn    : &av->sig_rx_txn;
	uint8_t *smsg = tx ? &av->sig_tx_msg    : &av->sig_rx_msg;
	uint8_t *sid  = tx ? &av->sig_tx_id     : &av->sig_rx_id;
	uint8_t *srem = tx ? &av->sig_tx_rem    : &av->sig_rx_rem;
	uint16_t *slen = tx ? &av->sig_tx_len   : &av->sig_rx_len;
	uint8_t *sbuf = tx ? av->sig_tx_buf     : av->sig_rx_buf;
	uint8_t txn, ptype, mtype;

	if (len < 1u) {
		av->sig_malformed++;
		return 0u;
	}
	txn = (p[0] >> 4) & 0x0fu;
	ptype = (p[0] >> 2) & 0x03u;
	mtype = p[0] & 0x03u;

	if (ptype == 0x00u) { /* SINGLE */
		if (len < 2u) { av->sig_malformed++; return 0u; }
		*act = false;
		return bt_ap_handle_avdtp_sig_msg(ap, tx, txn, mtype, p[1] & 0x3fu,
		    p + 2u, len - 2u, out_line, room);
	}
	if (ptype == 0x01u) { /* START: [hdr][num_pkts][sig_id][params...] */
		unsigned copy_len;
		if (len < 3u || p[1] < 2u) { av->sig_malformed++; return 0u; }
		copy_len = len - 3u;
		if (copy_len > BT_AP_SIG_REASM_SIZE) { av->sig_malformed++; return 0u; }
		*act = true;
		*stxn = txn;
		*smsg = mtype;
		*sid = p[2] & 0x3fu;
		*srem = (uint8_t)(p[1] - 1u);
		*slen = (uint16_t)copy_len;
		if (copy_len > 0u) memcpy(sbuf, p + 3u, copy_len);
		return 0u;
	}
	/* CONTINUE (0x02) or END (0x03) */
	if (!*act || *stxn != txn || *smsg != mtype || *srem == 0u) {
		av->sig_malformed++;
		*act = false;
		return 0u;
	}
	if (len - 1u > BT_AP_SIG_REASM_SIZE - *slen) {
		av->sig_malformed++;
		*act = false;
		return 0u;
	}
	if (len > 1u) {
		memcpy(sbuf + *slen, p + 1u, len - 1u);
		*slen = (uint16_t)(*slen + (len - 1u));
	}
	(*srem)--;
	if (ptype == 0x03u) {
		*act = false;
		return bt_ap_handle_avdtp_sig_msg(ap, tx, *stxn, *smsg,
		    *sid, sbuf, *slen, out_line, room);
	}
	return 0u;
}

static inline unsigned
bt_ap_handle_aacp(struct bt_airpods_state *ap, bool tx, const struct bt_ap_l2_slot *ch,
    const uint8_t *p, unsigned len, char *out_line, unsigned room)
{
	uint16_t mtu = tx ? ch->tx_mtu : ch->rx_mtu;

	if (len < 4u || (ch->state == BT_L2ST_OPEN && mtu >= BT_AP_MIN_L2_MTU && len > mtu)) {
		ap->aacp.malformed++;
		return 0u;
	}
	if (tx) ap->aacp.tx_frames++; else ap->aacp.rx_frames++;
	ap->aacp.last_len = (uint16_t)len;
	if (p[0] == 0x04u && p[1] == 0x00u && p[2] == 0x04u && p[3] == 0x00u) {
		ap->aacp.prefixed_frames++;
		if (len >= 6u) {
			ap->aacp.last_opcode = bt_ap_le16(p + 4u);
		}
		if (!ap->aacp.has_handshake) {
			ap->aacp.has_handshake = true;
			return bt_ap_fmt_line(ap, out_line, room, "aacp-pdu",
			    ch->handle, ap->aacp.last_opcode, len);
		}
	} else {
		ap->aacp.alt_frames++;
	}
	return 0u;
}

static inline void
bt_ap_parse_l2_cfg_opts(const uint8_t *opts, unsigned olen, uint16_t *mtu_out,
    uint8_t *rfc_mode_out, bool *invalid)
{
	unsigned off = 0u;

	while (off + 2u <= olen) {
		uint8_t otype = opts[off] & 0x7fu;
		uint8_t osize = opts[off + 1u];
		if (osize > olen - (off + 2u)) {
			*invalid = true;
			return;
		}
		if (otype == 0x01u) {
			if (osize != 2u) { *invalid = true; return; }
			uint16_t mtu = bt_ap_le16(opts + off + 2u);
			if (mtu < BT_AP_MIN_L2_MTU) {
				*invalid = true;
			} else if (mtu_out != NULL) {
				*mtu_out = mtu;
			}
		} else if (otype == 0x04u && osize >= 1u && rfc_mode_out != NULL) {
			*rfc_mode_out = opts[off + 2u];
		}
		off += 2u + osize;
	}
}

static inline unsigned
bt_ap_handle_l2_sig(struct bt_airpods_state *ap, uint16_t handle, bool tx,
    const uint8_t *sig, unsigned rem, char *out_line, unsigned room)
{
	unsigned emitted = 0u;

	while (rem >= 4u) {
		uint8_t code = sig[0];
		uint8_t id = sig[1];
		unsigned slen = bt_ap_le16(sig + 2u);
		const uint8_t *b = sig + 4u;

		if (slen > rem - 4u) {
			ap->l2_malformed++;
			break;
		}
		if (code == 0x02u && slen == 4u && id != 0u) {
			uint16_t psm = bt_ap_le16(b);
			uint16_t scid = bt_ap_le16(b + 2u);
			if ((psm == BT_PSM_SDP || psm == BT_PSM_RFCOMM || psm == BT_PSM_AVCTP ||
			    psm == BT_PSM_AVDTP || psm == BT_PSM_AACP) && scid >= 0x40u) {
				struct bt_ap_l2_slot *slot = NULL;
				for (unsigned i = 0u; i < BT_AP_MAX_L2CAP; i++) {
					struct bt_ap_l2_slot *c = &ap->l2[i];
					if (!c->used && slot == NULL) slot = c;
					if (c->used && c->handle == handle && c->opened_tx == tx &&
					    (c->opener_cid == scid || (!c->peer_cid && c->id == id))) {
						slot = c;
						break;
					}
				}
				if (slot == NULL) {
					ap->l2_full++;
				} else {
					*slot = (struct bt_ap_l2_slot){
						.handle = handle,
						.psm = psm,
						.opener_cid = scid,
						.peer_cid = 0u,
						.tx_mtu = BT_AP_DEFAULT_L2_MTU,
						.rx_mtu = BT_AP_DEFAULT_L2_MTU,
						.id = id,
						.state = BT_L2ST_PENDING,
						.role = BT_AVDTP_ROLE_NONE,
						.opened_tx = tx,
						.used = true,
					};
				}
			}
		} else if (code == 0x03u && slen == 8u) {
			uint16_t dcid = bt_ap_le16(b);
			uint16_t scid = bt_ap_le16(b + 2u);
			uint16_t res = bt_ap_le16(b + 4u);
			for (unsigned i = 0u; i < BT_AP_MAX_L2CAP; i++) {
				struct bt_ap_l2_slot *c = &ap->l2[i];
				if (!c->used || c->handle != handle || c->opened_tx == tx ||
				    c->id != id || c->opener_cid != scid) {
					continue;
				}
				if (res == 0x0000u && dcid >= 0x40u) {
					c->peer_cid = dcid;
					c->state = BT_L2ST_CONFIG;
					if (c->psm == BT_PSM_AVDTP) {
						bool has_sig = false;
						for (unsigned j = 0u; j < BT_AP_MAX_L2CAP; j++) {
							if (j != i && ap->l2[j].used && ap->l2[j].handle == handle &&
							    ap->l2[j].psm == BT_PSM_AVDTP &&
							    ap->l2[j].role == BT_AVDTP_ROLE_SIG) {
								has_sig = true;
								break;
							}
						}
						c->role = has_sig ? BT_AVDTP_ROLE_MEDIA : BT_AVDTP_ROLE_SIG;
					}
					if (c->psm == BT_PSM_AACP && emitted == 0u) {
						emitted = bt_ap_fmt_line(ap, out_line, room, "aacp-conn",
						    handle, scid, dcid);
					}
				} else if (res == 0x0001u) {
					c->state = BT_L2ST_PENDING;
				} else {
					c->used = false;
					c->state = BT_L2ST_FREE;
				}
				break;
			}
		} else if (code == 0x04u && slen >= 4u) {
			uint16_t dcid = bt_ap_le16(b);
			uint16_t flags = bt_ap_le16(b + 2u);
			bool bad = false;
			(void)flags;
			for (unsigned i = 0u; i < BT_AP_MAX_L2CAP; i++) {
				struct bt_ap_l2_slot *c = &ap->l2[i];
				if (!c->used || c->handle != handle) continue;
				if ((c->opened_tx == tx && c->peer_cid == dcid) ||
				    (c->opened_tx != tx && c->opener_cid == dcid)) {
					/* Sender configures receiver's incoming MTU */
					bt_ap_parse_l2_cfg_opts(b + 4u, slen - 4u,
					    tx ? &c->rx_mtu : &c->tx_mtu, &c->rfc_mode, &bad);
					if (bad) ap->cfg_invalid++;
					break;
				}
			}
		} else if (code == 0x05u && slen >= 6u) {
			uint16_t scid = bt_ap_le16(b);
			uint16_t flags = bt_ap_le16(b + 2u);
			uint16_t res = bt_ap_le16(b + 4u);
			bool bad = false;
			for (unsigned i = 0u; i < BT_AP_MAX_L2CAP; i++) {
				struct bt_ap_l2_slot *c = &ap->l2[i];
				if (!c->used || c->handle != handle) continue;
				if ((c->opened_tx == tx && c->peer_cid == scid) ||
				    (c->opened_tx != tx && c->opener_cid == scid)) {
					bt_ap_parse_l2_cfg_opts(b + 6u, slen - 6u,
					    tx ? &c->tx_mtu : &c->rx_mtu, &c->rfc_mode, &bad);
					if (bad) ap->cfg_invalid++;
					if (res == 0x0000u && (flags & 1u) == 0u) {
						if (tx) c->cfg_tx_ok = true; else c->cfg_rx_ok = true;
						if (c->cfg_tx_ok && c->cfg_rx_ok) {
							c->state = BT_L2ST_OPEN;
							if (c->psm == BT_PSM_AACP && emitted == 0u) {
								emitted = bt_ap_fmt_line(ap, out_line, room,
								    "aacp-open", handle, c->tx_mtu, c->rx_mtu);
							}
						}
					}
					break;
				}
			}
		} else if ((code == 0x06u || code == 0x07u) && slen == 4u) {
			uint16_t dcid = bt_ap_le16(b);
			uint16_t scid = bt_ap_le16(b + 2u);
			for (unsigned i = 0u; i < BT_AP_MAX_L2CAP; i++) {
				struct bt_ap_l2_slot *c = &ap->l2[i];
				bool init = (code == 0x06u) ? (c->opened_tx == tx) : (c->opened_tx != tx);
				if (c->used && c->handle == handle &&
				    c->opener_cid == (init ? scid : dcid) &&
				    (c->peer_cid == 0u || c->peer_cid == (init ? dcid : scid))) {
					if (code == 0x06u) {
						c->state = BT_L2ST_CLOSING;
					} else {
						uint16_t closed_psm = c->psm;
						if (c->psm == BT_PSM_AVDTP && c->role == BT_AVDTP_ROLE_SIG) {
							ap->avdtp.state = BT_AVDTP_ST_IDLE;
							ap->avdtp.pending_valid = false;
							ap->avdtp.peer_pending_valid = false;
							ap->avdtp.sig_rx_active = false;
							ap->avdtp.sig_tx_active = false;
							ap->avdtp.cand_valid = false;
						} else if (c->psm == BT_PSM_AVDTP && c->role == BT_AVDTP_ROLE_MEDIA) {
							if (ap->avdtp.state == BT_AVDTP_ST_OPEN ||
							    ap->avdtp.state == BT_AVDTP_ST_STREAMING ||
							    ap->avdtp.state == BT_AVDTP_ST_SUSPENDED) {
								ap->avdtp.state = BT_AVDTP_ST_IDLE;
							}
							ap->avdtp.has_rx_seq = false;
						}
						c->used = false;
						c->state = BT_L2ST_FREE;
						c->role = BT_AVDTP_ROLE_NONE;
						if (closed_psm == BT_PSM_AACP &&
						    !bt_ap_has_any_l2_psm(ap, BT_PSM_AACP)) {
							ap->aacp.has_handshake = false;
						}
					}
					break;
				}
			}
		}
		sig += 4u + slen;
		rem -= 4u + slen;
	}
	return emitted;
}

static inline unsigned
bt_ap_dispatch_l2_pdu(struct bt_airpods_state *ap, uint16_t handle, bool tx, uint16_t cid,
    const uint8_t *payload, unsigned plen, struct bt_ap_media_frame *media_out,
    char *out_line, unsigned room)
{
	if (cid == 0x0001u) {
		return bt_ap_handle_l2_sig(ap, handle, tx, payload, plen, out_line, room);
	}
	if (cid < 0x40u) {
		return 0u;
	}
	for (unsigned i = 0u; i < BT_AP_MAX_L2CAP; i++) {
		const struct bt_ap_l2_slot *c = &ap->l2[i];
		uint16_t expect_cid;

		if (!c->used || c->handle != handle || c->peer_cid == 0u) {
			continue;
		}
		expect_cid = (tx == c->opened_tx) ? c->peer_cid : c->opener_cid;
		if (expect_cid != cid) {
			continue;
		}
		if (c->psm == BT_PSM_AACP) {
			return bt_ap_handle_aacp(ap, tx, c, payload, plen, out_line, room);
		}
		if (c->psm == BT_PSM_AVDTP) {
			if (c->role == BT_AVDTP_ROLE_SIG) {
				return bt_ap_handle_avdtp_sig(ap, tx, payload, plen, out_line, room);
			}
			if (c->role == BT_AVDTP_ROLE_MEDIA) {
				struct bt_rtp_info rtp;
				struct bt_avdtp_state *av = &ap->avdtp;

				if (!bt_ap_parse_rtp(payload, plen, &rtp)) {
					av->media_malformed++;
					return 0u;
				}
				if (!tx) {
					if (av->has_rx_seq) {
						uint16_t diff = (uint16_t)(rtp.seq - av->last_rx_seq);
						if (diff == 0u) {
							av->rtp_dups++;
						} else if (diff > 1u && diff < 0x8000u) {
							av->rtp_gaps += (uint32_t)(diff - 1u);
						}
					}
					av->has_rx_seq = true;
					av->last_rx_seq = rtp.seq;
					av->media_rx_pkts++;
					av->media_rx_bytes += rtp.payload_len;
				} else {
					av->media_tx_pkts++;
					av->media_tx_bytes += rtp.payload_len;
				}
				const uint8_t *mp = payload + rtp.payload_off;
				unsigned mlen = rtp.payload_len;
				if (av->codec == BT_AP_CODEC_SBC) {
					struct bt_sbc_media_info sbc;
					if (!bt_ap_parse_sbc_media(mp, mlen, &sbc)) {
						av->media_malformed++;
						return 0u;
					}
					if (media_out != NULL) {
						*media_out = (struct bt_ap_media_frame){
							.valid = true,
							.tx = tx,
							.handle = handle,
							.cid = cid,
							.codec = BT_AP_CODEC_SBC,
							.channels = av->channels,
							.sample_rate = av->sample_rate,
							.rtp_seq = rtp.seq,
							.rtp_ts = rtp.ts,
							.flags = (uint8_t)((sbc.fragmented << 2) | (sbc.start << 1) | sbc.last),
							.payload = mp + sbc.data_off,
							.payload_len = sbc.data_len,
						};
					}
				} else if (av->codec == BT_AP_CODEC_AAC_LC) {
					struct bt_aac_media_info aac;
					if (!bt_ap_parse_aac_media(mp, mlen, &aac)) {
						av->media_malformed++;
						return 0u;
					}
					if (media_out != NULL) {
						*media_out = (struct bt_ap_media_frame){
							.valid = true,
							.tx = tx,
							.handle = handle,
							.cid = cid,
							.codec = BT_AP_CODEC_AAC_LC,
							.channels = av->channels,
							.sample_rate = av->sample_rate,
							.rtp_seq = rtp.seq,
							.rtp_ts = rtp.ts,
							.flags = rtp.marker,
							.payload = mp + aac.data_off,
							.payload_len = aac.data_len,
						};
					}
				}
				return 0u;
			}
		}
		break;
	}
	return 0u;
}

static inline unsigned
bt_ap_observe_acl(struct bt_airpods_state *ap, bool tx, const uint8_t *p, unsigned len,
    struct bt_ap_media_frame *media_out, char *out_line, unsigned room)
{
	uint16_t hdr, handle, pb, bc;

	if (media_out != NULL) {
		media_out->valid = false;
	}
	if (ap == NULL || p == NULL || len < 5u || p[0] != BT_H4_ACL || bt_h4_length(p, len) != len) {
		return 0u;
	}
	hdr = bt_ap_le16(p + 1u);
	handle = hdr & 0x0fffu;
	pb = (hdr >> 12) & 0x03u;
	bc = (hdr >> 14) & 0x03u;
	if (handle > 0x0effu || hdr == 0x2edcu || bc != 0x00u) {
		return 0u;
	}
	if (pb == 0x03u || (!tx && pb == 0x00u)) {
		ap->invalid_pb++;
		return 0u;
	}
	if (pb == 0x01u) {
		/* Continuing fragment (must match both ACL handle and direction) */
		unsigned frag_len = len - 5u;
		for (unsigned i = 0u; i < BT_AP_MAX_REASM; i++) {
			struct bt_ap_reasm_slot *r = &ap->reasm[i];
			if (!r->active || r->handle != handle || r->tx != tx) continue;
			if (frag_len > (unsigned)(r->expected - r->have) ||
			    frag_len > BT_AP_REASM_SIZE - r->have) {
				r->active = false;
				r->have = 0u;
				ap->reasm_overflow++;
				return 0u;
			}
			memcpy(r->buf + r->have, p + 5u, frag_len);
			r->have = (uint16_t)(r->have + frag_len);
			if (r->have == r->expected) {
				r->active = false;
				return bt_ap_dispatch_l2_pdu(ap, handle, tx, r->cid,
				    r->buf, r->expected, media_out, out_line, room);
			}
			return 0u;
		}
		ap->orphan_cont++;
		return 0u;
	}
	/* First fragment: PB == 0x02 (either way) or PB == 0x00 (Host-to-Controller tx only) */
	if (len < 9u) {
		ap->l2_malformed++;
		return 0u;
	}
	{
		unsigned l2_len = bt_ap_le16(p + 5u);
		uint16_t cid = bt_ap_le16(p + 7u);
		unsigned avail = len - 9u;

		if (avail > l2_len) {
			ap->l2_malformed++;
			return 0u;
		}
		if (avail == l2_len) {
			return bt_ap_dispatch_l2_pdu(ap, handle, tx, cid,
			    p + 9u, l2_len, media_out, out_line, room);
		}
		if (l2_len > BT_AP_REASM_SIZE) {
			ap->reasm_overflow++;
			return 0u;
		}
		/* Stash into bounded reassembly slot (evict stale slot for same handle + direction) */
		struct bt_ap_reasm_slot *dst = NULL;
		for (unsigned i = 0u; i < BT_AP_MAX_REASM; i++) {
			if (ap->reasm[i].active && ap->reasm[i].handle == handle && ap->reasm[i].tx == tx) {
				dst = &ap->reasm[i];
				break;
			}
			if (!ap->reasm[i].active && dst == NULL) {
				dst = &ap->reasm[i];
			}
		}
		if (dst == NULL) {
			dst = &ap->reasm[tx ? 0u : (BT_AP_MAX_REASM - 1u)];
		}
		dst->handle = handle;
		dst->cid = cid;
		dst->expected = (uint16_t)l2_len;
		dst->have = (uint16_t)avail;
		dst->tx = tx;
		dst->active = true;
		memcpy(dst->buf, p + 9u, avail);
		return 0u;
	}
}

static inline void
bt_ap_observe_sco(struct bt_airpods_state *ap, bool tx, const uint8_t *p, unsigned len)
{
	uint16_t h;

	if (ap == NULL || p == NULL || len < 4u || p[0] != BT_H4_SCO || bt_h4_length(p, len) != len) {
		return;
	}
	h = bt_ap_le16(p + 1u) & 0x0fffu;
	if (h > 0x0effu || h == 0x2edcu) {
		ap->sco.malformed++;
		return;
	}
	if (tx) {
		ap->sco.tx_pkts++;
		ap->sco.tx_bytes += len - 4u;
	} else {
		ap->sco.rx_pkts++;
		ap->sco.rx_bytes += len - 4u;
	}
}

/* ---------------- Honest State Queries ---------------- */

static inline bool
bt_ap_active_br_handle(const struct bt_airpods_state *ap, uint16_t *handle_out)
{
	if (ap == NULL) {
		return false;
	}
	if (ap->last_ssp_slot < BT_AP_MAX_HANDLES && ap->ssp[ap->last_ssp_slot].active) {
		if (handle_out != NULL) *handle_out = ap->ssp[ap->last_ssp_slot].handle;
		return true;
	}
	for (unsigned i = 0u; i < BT_AP_MAX_HANDLES; i++) {
		if (ap->ssp[i].active) {
			if (handle_out != NULL) *handle_out = ap->ssp[i].handle;
			return true;
		}
	}
	return false;
}

static inline const struct bt_ap_l2_slot *
bt_ap_find_open_psm(const struct bt_airpods_state *ap, uint16_t psm, uint8_t role)
{
	if (ap == NULL) {
		return NULL;
	}
	for (unsigned i = 0u; i < BT_AP_MAX_L2CAP; i++) {
		const struct bt_ap_l2_slot *c = &ap->l2[i];
		if (!c->used || c->psm != psm || c->state != BT_L2ST_OPEN || c->peer_cid == 0u) {
			continue;
		}
		if (role != BT_AVDTP_ROLE_NONE && c->role != role) {
			continue;
		}
		return c;
	}
	return NULL;
}

static inline bool
bt_ap_active_avdtp_media(const struct bt_airpods_state *ap, uint16_t *handle_out,
    uint16_t *tx_cid_out, uint8_t *codec_out, uint32_t *sr_out, uint8_t *ch_out)
{
	const struct bt_ap_l2_slot *c;

	if (ap == NULL || ap->avdtp.state != BT_AVDTP_ST_STREAMING) {
		return false;
	}
	c = bt_ap_find_open_psm(ap, BT_PSM_AVDTP, BT_AVDTP_ROLE_MEDIA);
	if (c == NULL) {
		return false;
	}
	if (handle_out != NULL) *handle_out = c->handle;
	if (tx_cid_out != NULL) *tx_cid_out = c->opened_tx ? c->peer_cid : c->opener_cid;
	if (codec_out != NULL) *codec_out = ap->avdtp.codec;
	if (sr_out != NULL) *sr_out = ap->avdtp.sample_rate;
	if (ch_out != NULL) *ch_out = ap->avdtp.channels;
	return true;
}

static inline uint32_t
bt_ap_link_state(const struct bt_airpods_state *ap)
{
	uint32_t st = BT_LINK_ST_IDLE;
	const struct bt_ssp_slot *sl = NULL;

	if (ap == NULL) {
		return BT_LINK_ST_IDLE;
	}
	if (ap->last_ssp_slot < BT_AP_MAX_HANDLES && ap->ssp[ap->last_ssp_slot].active) {
		sl = &ap->ssp[ap->last_ssp_slot];
	} else {
		for (unsigned i = 0u; i < BT_AP_MAX_HANDLES; i++) {
			if (ap->ssp[i].active) { sl = &ap->ssp[i]; break; }
		}
	}
	if (sl == NULL) {
		return BT_LINK_ST_IDLE;
	}
	st = BT_LINK_ST_ACL_UP;
	if (sl->state >= BT_SSP_COMPLETE_OK && sl->state != BT_SSP_FAILED) {
		st = BT_LINK_ST_SSP_OK;
	}
	if (sl->state == BT_SSP_ENCRYPTED) {
		st = BT_LINK_ST_ENCRYPTED;
	}
	if (bt_ap_find_open_psm(ap, BT_PSM_AACP, BT_AVDTP_ROLE_NONE) != NULL) {
		st = BT_LINK_ST_AACP_OPEN;
	}
	if (ap->avdtp.state >= BT_AVDTP_ST_OPEN && ap->avdtp.state <= BT_AVDTP_ST_SUSPENDED) {
		st = (ap->avdtp.state == BT_AVDTP_ST_STREAMING &&
		    bt_ap_find_open_psm(ap, BT_PSM_AVDTP, BT_AVDTP_ROLE_MEDIA) != NULL) ?
		    BT_LINK_ST_STREAMING : BT_LINK_ST_AVDTP_OPEN;
	}
	return st;
}

#endif /* VENICE_BT_AIRPODS_PROTO_H */
