/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Shared ABI and bounded ring/control bridge for /dev/hakios-btaudio
 * (mediaserverd / BTAudioSkywalk / audioaccessoryd A2DP sink/source & HFP SCO).
 *
 * Pure: zero heap, zero locks, zero FP/SIMD, strictly honest fail-closed errors.
 * Boot-arg gating (bt_a2dp_bridge=):
 *   0 = OFF (default): /dev/hakios-btaudio returns ENODEV; zero interference.
 *   1 = OBSERVE: read-only status + RX ring of real decoded A2DP media frames.
 *   2 = INJECT: also accepts validated encoded SBC/AAC TX frames & SCO setup/disc/gain.
 */
#ifndef VENICE_BT_AUDIO_BRIDGE_H
#define VENICE_BT_AUDIO_BRIDGE_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#ifdef KERNEL
#include <sys/ioccom.h>
#else
#include <sys/ioctl.h>
#endif

#include "bt_airpods_proto.h"

#define BTAUDIO_ABI_VERSION         1u
#define BTAUDIO_FRAME_MAGIC         0x42544146u /* "BTAF" */
#define BTAUDIO_STATUS_MAGIC        0x42544153u /* "BTAS" */
#define BTAUDIO_SCO_MAGIC           0x42545343u /* "BTSC" */

#define BTAUDIO_MODE_OFF            0u
#define BTAUDIO_MODE_OBSERVE        1u
#define BTAUDIO_MODE_INJECT         2u

#define BTAUDIO_CODEC_SBC           1u
#define BTAUDIO_CODEC_AAC_LC        2u
#define BTAUDIO_CODEC_PCM_S16LE     3u
#define BTAUDIO_CODEC_MSBC          4u
#define BTAUDIO_CODEC_CVSD          5u

#define BTAUDIO_DIR_RX              0u
#define BTAUDIO_DIR_TX              1u

#define BTAUDIO_SCO_CMD_SETUP       1u
#define BTAUDIO_SCO_CMD_DISCONNECT  2u
#define BTAUDIO_SCO_CMD_GAIN_MUTE   3u

#define BTAUDIO_FRAME_MAX_PAYLOAD   1024u
#define BTAUDIO_RING_SLOTS          8u

/* Darwin XNU errno constants (verified via _Static_assert in bt_host.c) */
#define BTAUDIO_EPERM               1
#define BTAUDIO_EBUSY               16
#define BTAUDIO_ENODEV              19
#define BTAUDIO_EINVAL              22
#define BTAUDIO_EAGAIN              35
#define BTAUDIO_EALREADY            37
#define BTAUDIO_EMSGSIZE            40
#define BTAUDIO_EPROTONOSUPPORT     43
#define BTAUDIO_ENOTCONN            57

/* audio-v10 Bluetooth virtual route handoff contract (drivers/xnu-venice-p2-audio-v10). */
#ifndef HAKIOS_AUDIO_ROUTE_BT_A2DP
#define HAKIOS_AUDIO_ROUTE_BT_A2DP   2u
#define HAKIOS_AUDIO_ROUTE_BT_HFP    3u
#endif
#ifndef HAKIOS_AUDIO_BT_CAP_A2DP
#define HAKIOS_AUDIO_BT_CAP_A2DP     (1u << 0)
#define HAKIOS_AUDIO_BT_CAP_HFP      (1u << 1)
#endif
#ifndef _HAKIOS_AUDIO_BT_OPS_H_
#define HAKIOS_AUDIO_BT_OPS_VERSION  1u
#define HAKIOS_AUDIO_BT_OPS_SIZE     ((uint32_t)sizeof(struct hakios_audio_bt_ops))

struct hakios_audio_bt_ops {
	uint32_t version;
	uint32_t struct_size;
	uint32_t (*get_caps)(void);
	uint32_t (*get_sample_rate)(uint32_t route);
	int (*activate)(uint32_t route);
	int (*deactivate)(uint32_t route);
};

int hakios_audio_register_bt_ops(const struct hakios_audio_bt_ops *ops);
int hakios_audio_bt_disconnect(int reason);
void hakios_audio_bt_note_active(int active);
int hakios_audio_bt_is_active(void);
#endif /* !_HAKIOS_AUDIO_BT_OPS_H_ */
_Static_assert(sizeof(struct hakios_audio_bt_ops) == 40u, "hakios_audio_bt_ops ABI size");

struct btaudio_frame_hdr {
	uint32_t magic;       /* BTAUDIO_FRAME_MAGIC */
	uint16_t version;     /* BTAUDIO_ABI_VERSION */
	uint8_t  codec;       /* BTAUDIO_CODEC_* */
	uint8_t  dir;         /* BTAUDIO_DIR_RX / BTAUDIO_DIR_TX */
	uint32_t sample_rate; /* Hz (e.g. 44100, 48000) */
	uint16_t channels;    /* 1 or 2 */
	uint16_t rtp_seq;
	uint32_t rtp_ts;
	uint32_t flags;
	uint32_t payload_len; /* <= BTAUDIO_FRAME_MAX_PAYLOAD */
	uint32_t reserved;
};
_Static_assert(sizeof(struct btaudio_frame_hdr) == 32u, "btaudio_frame_hdr ABI size");

struct btaudio_status {
	uint32_t magic;            /* BTAUDIO_STATUS_MAGIC */
	uint16_t version;          /* BTAUDIO_ABI_VERSION */
	uint16_t struct_size;      /* sizeof(struct btaudio_status) */
	uint32_t bridge_mode;      /* BTAUDIO_MODE_* */
	uint32_t generation;
	uint16_t br_handle;        /* 0xffff if none */
	uint8_t  ssp_state;
	uint8_t  ssp_err;
	uint8_t  ssp_flags;
	uint8_t  enc_mode;
	uint8_t  aacp_state;
	uint8_t  avdtp_state;
	uint16_t aacp_tx_mtu;
	uint16_t aacp_rx_mtu;
	uint32_t aacp_tx_frames;
	uint32_t aacp_rx_frames;
	uint16_t aacp_last_opcode;
	uint8_t  avdtp_err;
	uint8_t  avdtp_codec;
	uint32_t avdtp_sample_rate;
	uint16_t avdtp_channels;
	uint16_t avdtp_sig_cid;
	uint16_t avdtp_media_cid;
	uint16_t sco_handle;
	uint32_t media_tx_pkts;
	uint32_t media_rx_pkts;
	uint32_t rtp_gaps;
	uint32_t media_malformed;
	uint8_t  sco_state;
	uint8_t  sco_codec;
	uint8_t  sco_mute;
	uint8_t  sco_mic_gain;
	uint8_t  sco_spk_gain;
	uint8_t  reserved0[3];
	uint32_t sco_tx_pkts;
	uint32_t sco_rx_pkts;
	uint32_t rx_ring_frames;
	uint32_t rx_ring_dropped;
	uint32_t tx_ring_frames;
	uint32_t tx_ring_dropped;
	uint32_t tx_ring_rejected;
	uint32_t link_state;
	uint32_t reserved1;
};
_Static_assert(sizeof(struct btaudio_status) == 112u, "btaudio_status ABI size");

struct btaudio_sco_ctl {
	uint32_t magic;       /* BTAUDIO_SCO_MAGIC */
	uint16_t version;     /* BTAUDIO_ABI_VERSION */
	uint8_t  cmd;         /* BTAUDIO_SCO_CMD_* */
	uint8_t  codec;       /* BT_HFP_CODEC_CVSD / BT_HFP_CODEC_MSBC */
	uint16_t acl_handle;  /* 0 = active BR/EDR handle */
	uint8_t  mute;        /* 0 or 1 */
	uint8_t  mic_gain;    /* 0..15 */
	uint8_t  spk_gain;    /* 0..15 */
	uint8_t  reserved[3];
};
_Static_assert(sizeof(struct btaudio_sco_ctl) == 16u, "btaudio_sco_ctl ABI size");

#define BTAUDIO_IOC_GET_STATUS  _IOR('B', 1, struct btaudio_status)
#define BTAUDIO_IOC_SCO_CTL     _IOW('B', 2, struct btaudio_sco_ctl)
#define BTAUDIO_IOC_FLUSH_RINGS _IO('B', 3)

struct btaudio_slot {
	struct btaudio_frame_hdr hdr;
	uint8_t data[BTAUDIO_FRAME_MAX_PAYLOAD];
};

struct btaudio_ring {
	struct btaudio_slot slots[BTAUDIO_RING_SLOTS];
	uint32_t head;
	uint32_t count;
	uint32_t dropped;
	uint32_t rejected;
};

static inline void
btaudio_ring_init(struct btaudio_ring *r)
{
	if (r != NULL) {
		memset(r, 0, sizeof(*r));
	}
}

static inline void
btaudio_ring_flush(struct btaudio_ring *r)
{
	if (r != NULL) {
		r->head = 0u;
		r->count = 0u;
	}
}

static inline bool
btaudio_ring_push(struct btaudio_ring *r, const struct btaudio_frame_hdr *hdr, const uint8_t *payload)
{
	uint32_t idx;

	if (r == NULL || hdr == NULL || hdr->magic != BTAUDIO_FRAME_MAGIC ||
	    hdr->version != BTAUDIO_ABI_VERSION || hdr->payload_len > BTAUDIO_FRAME_MAX_PAYLOAD) {
		if (r != NULL) r->rejected++;
		return false;
	}
	if (hdr->payload_len > 0u && payload == NULL) {
		r->rejected++;
		return false;
	}
	if (r->count >= BTAUDIO_RING_SLOTS) {
		r->dropped++;
		return false;
	}
	idx = (r->head + r->count) & (BTAUDIO_RING_SLOTS - 1u);
	r->slots[idx].hdr = *hdr;
	if (hdr->payload_len > 0u) {
		memcpy(r->slots[idx].data, payload, hdr->payload_len);
	}
	r->count++;
	return true;
}

static inline const struct btaudio_slot *
btaudio_ring_peek(const struct btaudio_ring *r)
{
	if (r == NULL || r->count == 0u) {
		return NULL;
	}
	return &r->slots[r->head & (BTAUDIO_RING_SLOTS - 1u)];
}

static inline void
btaudio_ring_consume(struct btaudio_ring *r)
{
	if (r != NULL && r->count > 0u) {
		r->head = (r->head + 1u) & (BTAUDIO_RING_SLOTS - 1u);
		r->count--;
	}
}

static inline bool
btaudio_ring_pop(struct btaudio_ring *r, struct btaudio_frame_hdr *hdr_out,
    uint8_t *buf_out, unsigned buf_room)
{
	const struct btaudio_slot *sl = btaudio_ring_peek(r);

	if (sl == NULL || hdr_out == NULL) {
		return false;
	}
	if (sl->hdr.payload_len > buf_room || (sl->hdr.payload_len > 0u && buf_out == NULL)) {
		return false;
	}
	*hdr_out = sl->hdr;
	if (sl->hdr.payload_len > 0u) {
		memcpy(buf_out, sl->data, sl->hdr.payload_len);
	}
	btaudio_ring_consume(r);
	return true;
}

/* Validate a TX frame written by userland before placing it into tx_audio_ring. */
static inline int
btaudio_validate_tx_frame(uint32_t mode, const struct bt_airpods_state *ap,
    const struct btaudio_frame_hdr *hdr, const uint8_t *payload)
{
	uint16_t h = 0u, tx_cid = 0u;
	uint8_t active_codec = BT_AP_CODEC_NONE;

	if (mode == BTAUDIO_MODE_OFF) {
		return BTAUDIO_ENODEV;
	}
	if (mode < BTAUDIO_MODE_INJECT) {
		return BTAUDIO_EPERM;
	}
	if (hdr == NULL || hdr->magic != BTAUDIO_FRAME_MAGIC || hdr->version != BTAUDIO_ABI_VERSION ||
	    hdr->dir != BTAUDIO_DIR_TX || hdr->payload_len == 0u ||
	    hdr->payload_len > BTAUDIO_FRAME_MAX_PAYLOAD || payload == NULL) {
		return BTAUDIO_EINVAL;
	}
	/* Refuse raw uncompressed PCM on radio CID: kernel has no DSP encoder/transcoder. */
	if (hdr->codec == BTAUDIO_CODEC_PCM_S16LE) {
		return BTAUDIO_EPROTONOSUPPORT;
	}
	if (hdr->codec != BTAUDIO_CODEC_SBC && hdr->codec != BTAUDIO_CODEC_AAC_LC) {
		return BTAUDIO_EINVAL;
	}
	if (!bt_ap_active_avdtp_media(ap, &h, &tx_cid, &active_codec, NULL, NULL)) {
		return BTAUDIO_ENOTCONN;
	}
	if (hdr->codec != active_codec) {
		return BTAUDIO_EINVAL;
	}
	if (hdr->codec == BTAUDIO_CODEC_SBC && (hdr->payload_len < 4u || payload[0] != 0x9cu)) {
		return BTAUDIO_EINVAL;
	}
	{
		const struct bt_ap_l2_slot *mc = bt_ap_find_open_psm(ap, BT_PSM_AVDTP, BT_AVDTP_ROLE_MEDIA);
		unsigned l2_overhead = 12u + ((hdr->codec == BTAUDIO_CODEC_SBC) ? 1u : 0u);
		if (mc != NULL && mc->tx_mtu >= BT_AP_MIN_L2_MTU &&
		    l2_overhead + hdr->payload_len > mc->tx_mtu) {
			return BTAUDIO_EMSGSIZE;
		}
	}
	return 0;
}

/* Validate and execute/build an HFP SCO control request. Returns 0 or Darwin errno. */
static inline int
btaudio_handle_sco_ctl(uint32_t mode, struct bt_airpods_state *ap,
    const struct btaudio_sco_ctl *ctl, uint8_t *cmd_out, unsigned room, unsigned *cmd_len_out)
{
	uint16_t br_h = 0u;

	if (cmd_len_out != NULL) {
		*cmd_len_out = 0u;
	}
	if (mode == BTAUDIO_MODE_OFF) {
		return BTAUDIO_ENODEV;
	}
	if (mode < BTAUDIO_MODE_INJECT) {
		return BTAUDIO_EPERM;
	}
	if (ap == NULL || ctl == NULL || ctl->magic != BTAUDIO_SCO_MAGIC ||
	    ctl->version != BTAUDIO_ABI_VERSION) {
		return BTAUDIO_EINVAL;
	}
	switch (ctl->cmd) {
	case BTAUDIO_SCO_CMD_SETUP: {
		uint16_t target;
		unsigned n;

		if (ctl->codec != BT_HFP_CODEC_CVSD && ctl->codec != BT_HFP_CODEC_MSBC) {
			return BTAUDIO_EINVAL;
		}
		if (!bt_ap_active_br_handle(ap, &br_h)) {
			return BTAUDIO_ENOTCONN;
		}
		target = (ctl->acl_handle == 0u) ? br_h : ctl->acl_handle;
		if (target != br_h && bt_ap_find_ssp(ap, target) < 0) {
			return BTAUDIO_ENOTCONN;
		}
		if (ap->sco.state != BT_SCO_ST_IDLE) {
			return BTAUDIO_EALREADY;
		}
		n = bt_ap_build_sco_setup_cmd(target, ctl->codec, cmd_out, room);
		if (n == 0u) {
			return BTAUDIO_EMSGSIZE;
		}
		if (cmd_len_out != NULL) *cmd_len_out = n;
		return 0;
	}
	case BTAUDIO_SCO_CMD_DISCONNECT: {
		unsigned n;

		if (ap->sco.state != BT_SCO_ST_CONNECTED) {
			return BTAUDIO_ENOTCONN;
		}
		n = bt_ap_build_sco_disc_cmd(ap->sco.sco_handle, 0x13u, cmd_out, room);
		if (n == 0u) {
			return BTAUDIO_EMSGSIZE;
		}
		if (cmd_len_out != NULL) *cmd_len_out = n;
		return 0;
	}
	case BTAUDIO_SCO_CMD_GAIN_MUTE:
		if (ctl->mute > 1u || ctl->mic_gain > 15u || ctl->spk_gain > 15u) {
			return BTAUDIO_EINVAL;
		}
		if (!bt_ap_active_br_handle(ap, &br_h)) {
			return BTAUDIO_ENOTCONN;
		}
		ap->sco.mute_mic = ctl->mute;
		ap->sco.mic_gain = ctl->mic_gain;
		ap->sco.spk_gain = ctl->spk_gain;
		return 0;
	default:
		return BTAUDIO_EINVAL;
	}
}

static inline void
btaudio_fill_status(struct btaudio_status *out, uint32_t mode, uint32_t generation,
    const struct bt_airpods_state *ap, const struct btaudio_ring *rx_r,
    const struct btaudio_ring *tx_r)
{
	const struct bt_ap_l2_slot *aacp_ch, *sig_ch, *med_ch;
	uint16_t br_h = 0xffffu;

	memset(out, 0, sizeof(*out));
	out->magic = BTAUDIO_STATUS_MAGIC;
	out->version = BTAUDIO_ABI_VERSION;
	out->struct_size = (uint16_t)sizeof(*out);
	out->bridge_mode = mode;
	out->generation = generation;
	out->br_handle = 0xffffu;
	if (ap != NULL) {
		if (bt_ap_active_br_handle(ap, &br_h)) {
			int idx = bt_ap_find_ssp(ap, br_h);
			out->br_handle = br_h;
			if (idx >= 0) {
				out->ssp_state = ap->ssp[idx].state;
				out->ssp_err = ap->ssp[idx].last_err;
				out->ssp_flags = ap->ssp[idx].flags;
				out->enc_mode = ap->ssp[idx].enc_mode;
			}
		}
		aacp_ch = bt_ap_find_open_psm(ap, BT_PSM_AACP, BT_AVDTP_ROLE_NONE);
		if (aacp_ch != NULL) {
			out->aacp_state = aacp_ch->state;
			out->aacp_tx_mtu = aacp_ch->tx_mtu;
			out->aacp_rx_mtu = aacp_ch->rx_mtu;
		}
		out->aacp_tx_frames = ap->aacp.tx_frames;
		out->aacp_rx_frames = ap->aacp.rx_frames;
		out->aacp_last_opcode = ap->aacp.last_opcode;
		sig_ch = bt_ap_find_open_psm(ap, BT_PSM_AVDTP, BT_AVDTP_ROLE_SIG);
		med_ch = bt_ap_find_open_psm(ap, BT_PSM_AVDTP, BT_AVDTP_ROLE_MEDIA);
		out->avdtp_sig_cid = sig_ch != NULL ?
		    (sig_ch->opened_tx ? sig_ch->peer_cid : sig_ch->opener_cid) : 0u;
		out->avdtp_media_cid = med_ch != NULL ?
		    (med_ch->opened_tx ? med_ch->peer_cid : med_ch->opener_cid) : 0u;
		out->avdtp_state = ap->avdtp.state;
		out->avdtp_err = ap->avdtp.last_err;
		out->avdtp_codec = ap->avdtp.codec;
		out->avdtp_sample_rate = ap->avdtp.sample_rate;
		out->avdtp_channels = ap->avdtp.channels;
		out->media_tx_pkts = ap->avdtp.media_tx_pkts;
		out->media_rx_pkts = ap->avdtp.media_rx_pkts;
		out->rtp_gaps = ap->avdtp.rtp_gaps;
		out->media_malformed = ap->avdtp.media_malformed;
		out->sco_state = ap->sco.state;
		out->sco_handle = ap->sco.sco_handle;
		out->sco_codec = ap->sco.codec;
		out->sco_mute = ap->sco.mute_mic;
		out->sco_mic_gain = ap->sco.mic_gain;
		out->sco_spk_gain = ap->sco.spk_gain;
		out->sco_tx_pkts = ap->sco.tx_pkts;
		out->sco_rx_pkts = ap->sco.rx_pkts;
		out->link_state = bt_ap_link_state(ap);
	}
	if (rx_r != NULL) {
		out->rx_ring_frames = rx_r->count;
		out->rx_ring_dropped = rx_r->dropped;
	}
	if (tx_r != NULL) {
		out->tx_ring_frames = tx_r->count;
		out->tx_ring_dropped = tx_r->dropped;
		out->tx_ring_rejected = tx_r->rejected;
	}
}

/* Compute honest audio-v10 BT route capability bits, negotiated sample rates, and AVDTP media TX MTU. */
static inline uint32_t
bt_ap_audio_route_caps(const struct bt_airpods_state *ap, uint32_t *a2dp_rate_out,
    uint32_t *hfp_rate_out, uint16_t *avdtp_tx_mtu_out)
{
	const struct bt_ap_l2_slot *med_ch;
	uint32_t caps = 0u, a2dp_rate = 0u, hfp_rate = 0u;
	uint16_t tx_mtu = 0u;

	if (ap != NULL) {
		med_ch = bt_ap_find_open_psm(ap, BT_PSM_AVDTP, BT_AVDTP_ROLE_MEDIA);
		if (med_ch != NULL) {
			tx_mtu = med_ch->tx_mtu;
			if (ap->avdtp.state == BT_AVDTP_ST_OPEN ||
			    ap->avdtp.state == BT_AVDTP_ST_STREAMING ||
			    ap->avdtp.state == BT_AVDTP_ST_SUSPENDED) {
				caps |= HAKIOS_AUDIO_BT_CAP_A2DP;
				a2dp_rate = (ap->avdtp.sample_rate != 0u) ? ap->avdtp.sample_rate : 48000u;
			}
		}
		if (ap->sco.state == BT_SCO_ST_CONNECTED && ap->sco.sco_handle != 0u) {
			caps |= HAKIOS_AUDIO_BT_CAP_HFP;
			hfp_rate = (ap->sco.codec == BT_HFP_CODEC_CVSD) ? 8000u : 16000u;
		}
	}
	if (a2dp_rate_out != NULL) *a2dp_rate_out = a2dp_rate;
	if (hfp_rate_out != NULL) *hfp_rate_out = hfp_rate;
	if (avdtp_tx_mtu_out != NULL) *avdtp_tx_mtu_out = tx_mtu;
	return caps;
}

#endif /* VENICE_BT_AUDIO_BRIDGE_H */
