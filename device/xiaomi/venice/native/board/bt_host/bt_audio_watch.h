/* SPDX-License-Identifier: APSL-2.0 */
#ifndef VENICE_BT_AUDIO_WATCH_H
#define VENICE_BT_AUDIO_WATCH_H

#include "bt_hci.h"

/* Passive H4 metadata, owned by the transport worker. Never keep packet bytes,
 * addresses, keys, voice, media or RFCOMM commands. The table stores only the
 * transient CID pair needed to classify L2CAP packets in this generation.
 * An AVDTP channel can be signalling or media. RFCOMM is not proof of HFP. */
#define BT_AUDIO_MAX_CHANNELS 12u
#define BT_AUDIO_LOG_NS 5000000000ULL
struct bt_audio_channel {
	uint16_t handle, opener_cid, peer_cid;
	uint8_t id, psm;
	bool opened_tx;
};
struct bt_audio_watch {
	struct bt_audio_channel chan[BT_AUDIO_MAX_CHANNELS];
	uint32_t connected, failed, closed;
	uint32_t acl_tx, acl_rx, sco_tx, sco_rx, sync_setup, sync_ok, sync_fail;
	uint32_t avdtp_req, avdtp_ok, avdtp_tx, avdtp_rx, avctp_ok, rfcomm_ok;
	uint32_t partial, full, refused;
	uint64_t last_log;
	uint8_t path_in, path_out, status;
	bool has_path, dirty, announced;
};

static inline uint16_t
bt_audio_le16(const uint8_t *p)
{
	return (uint16_t)((unsigned)p[0] | ((unsigned)p[1] << 8));
}

static inline void
bt_audio_forget(struct bt_audio_watch *a, uint16_t handle)
{
	for (unsigned i=0; i<BT_AUDIO_MAX_CHANNELS; i++)
		if (a->chan[i].handle == handle) a->chan[i].psm = 0u;
}

static inline void
bt_audio_signal(struct bt_audio_watch *a, uint16_t handle, bool tx,
    const uint8_t *p, unsigned n)
{
	while (n >= 4u) {
		uint8_t code = p[0], id = p[1];
		unsigned len = bt_audio_le16(p+2);
		if (len > n-4u || !id) { a->partial++; return; }
		const uint8_t *b = p+4;
		if (code == 2u && len == 4u) {
			unsigned psm = bt_audio_le16(b);
			uint16_t src = bt_audio_le16(b+2);
			if ((psm == 0x19u || psm == 0x17u || psm == 3u) && src >= 0x40u) {
				struct bt_audio_channel *slot = NULL;
				for (unsigned i=0; i<BT_AUDIO_MAX_CHANNELS; ++i) {
					struct bt_audio_channel *c = &a->chan[i];
					if (!c->psm && !slot) slot = c;
					if (c->psm && c->handle == handle && c->opened_tx == tx &&
					    (c->opener_cid == src || (!c->peer_cid && c->id == id))) {
						slot = c;
						break;
					}
				}
				if (psm == 0x19u) a->avdtp_req++;
				if (!slot) a->full++;
				else *slot = (struct bt_audio_channel){ handle, src, 0u, id, (uint8_t)psm, tx };
			}
		} else if (code == 3u && len == 8u) {
			uint16_t dst = bt_audio_le16(b), src = bt_audio_le16(b+2);
			uint16_t result = bt_audio_le16(b+4);
			for (unsigned i=0; i<BT_AUDIO_MAX_CHANNELS; ++i) {
				struct bt_audio_channel *c = &a->chan[i];
				if (!c->psm || c->handle != handle || c->opened_tx == tx ||
				    c->peer_cid || c->id != id || c->opener_cid != src) continue;
				if (result == 0u && dst >= 0x40u) {
					c->peer_cid = dst;
					if (c->psm == 0x19u) a->avdtp_ok++;
					else if (c->psm == 0x17u) a->avctp_ok++;
					else a->rfcomm_ok++;
				} else if (result != 1u) {
					a->refused++;
					c->psm = 0u;
				}
				break;
			}
		} else if ((code == 6u || code == 7u) && len == 4u) {
			uint16_t dst = bt_audio_le16(b), src = bt_audio_le16(b+2);
			for (unsigned i=0; i<BT_AUDIO_MAX_CHANNELS; ++i) {
				struct bt_audio_channel *c = &a->chan[i];
				bool initiated = c->opened_tx == (code == 6u ? tx : !tx);
				if (c->psm && c->peer_cid && c->handle == handle &&
				    c->opener_cid == (initiated ? src : dst) && c->peer_cid == (initiated ? dst : src))
					c->psm = 0u;
			}
		}
		n -= len+4u;
		p += len+4u;
	}
	if (n) a->partial++;
}

static inline void
bt_audio_observe(struct bt_audio_watch *a, bool tx, const uint8_t *p, unsigned n)
{
	if (!p || !n || bt_h4_length(p,n) != n) return;
	if (p[0] == BT_H4_ACL) {
		uint16_t hdr = bt_audio_le16(p+1);
		uint16_t handle = hdr & 0xfffu;
		if (handle > 0xeffu || hdr == 0x2edcu) return;
		a->dirty = true;
		if (tx) a->acl_tx++; else a->acl_rx++;
		if (((hdr >> 12) & 3u) == 1u) return; /* no continuation payload parsing */
		if (n < 9u) { a->partial++; return; }
		uint16_t cid = bt_audio_le16(p+7);
		unsigned l2 = bt_audio_le16(p+5);
		if (l2 != n-9u) { a->partial++; return; }
		if (cid == 1u) {
			bt_audio_signal(a,handle,tx,p+9,l2);
		} else if (l2 && cid >= 0x40u) {
			for (unsigned i=0; i<BT_AUDIO_MAX_CHANNELS; ++i) {
				const struct bt_audio_channel *c = &a->chan[i];
				if (c->psm == 0x19u && c->peer_cid && c->handle == handle &&
				    (tx == c->opened_tx ? c->peer_cid : c->opener_cid) == cid) {
					if (tx) a->avdtp_tx++; else a->avdtp_rx++;
					break;
				}
			}
		}
	} else if (p[0] == BT_H4_SCO) {
		if (n > 4u) {
			if (tx) a->sco_tx++; else a->sco_rx++;
			a->dirty = true;
		}
	} else if (tx && p[0] == BT_H4_COMMAND) {
		uint16_t op = bt_opcode(p,n);
		if ((op == 0x043du && n == 63u) || (op == 0x043eu && n == 67u)) {
			/* Enhanced Setup has a 2-byte handle, Accept a 6-byte address. */
			unsigned at = op == 0x043du ? 54u : 58u;
			a->path_in = p[at]; a->path_out = p[at+1];
			a->has_path = true;
		} else if ((op == 0x0428u && n == 21u) || (op == 0x0429u && n == 25u) ||
		           (op == 0x0407u && n == 8u)) {
			a->has_path = false;
			a->path_in = a->path_out = 0;
		} else return;
		a->sync_setup++;
		a->dirty = true;
	} else if (!tx && p[0] == BT_H4_EVENT) {
		if (p[1] == 3u && n == 14u && p[12] == 1u) {
			if (p[3]) a->failed++;
			else {
				bt_audio_forget(a,bt_audio_le16(p+4) & 0xfffu);
				a->connected++;
			}
		} else if (p[1] == 5u && n == 7u && !p[3]) {
			bt_audio_forget(a,bt_audio_le16(p+4) & 0xfffu);
			a->closed++;
		} else if ((p[1] == 0x2cu && n == 20u) ||
		           (p[1] == 3u && n == 14u && (p[12] == 0u || p[12] == 2u))) {
			if (p[3]) a->sync_fail++; else a->sync_ok++;
		} else return;
		a->status = p[3];
		a->dirty = true;
	}
}

static inline bool
bt_audio_log_due(struct bt_audio_watch *a, uint64_t now_ns, bool flush)
{
	if (a->announced && (!a->dirty || (!flush && now_ns-a->last_log < BT_AUDIO_LOG_NS)))
		return false;
	a->dirty = false;
	a->announced = true;
	a->last_log = now_ns;
	return true;
}
#endif
