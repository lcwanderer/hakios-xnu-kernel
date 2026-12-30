/* SPDX-License-Identifier: APSL-2.0 */
#ifndef VENICE_BT_SESSION_H
#define VENICE_BT_SESSION_H

#include "bt_queue.h"
#include "bt_classic_le.h"
#include "bt_scan_live.h"
#include "bt_audio_watch.h"
#include "bt_classic_diag.h"
#include "bt_airpods_proto.h"
#include "bt_wifi_coex.h"

/* Only the transport worker owns these fields. On a new Skywalk
 * connection no translated command, delayed advertising completion, or
 * multi-step atomic scan sequence from the previous daemon belongs to
 * the current client. */
#define VENICE_BT_PENDING 4

#define VENICE_BT_SCAN_IDLE        0u
#define VENICE_BT_SCAN_WAIT_STOP   1u   /* sent 0x2042(0) before 0x2041 */
#define VENICE_BT_SCAN_WAIT_PARAMS 2u   /* sent 0x2041 */
#define VENICE_BT_SCAN_WAIT_ENABLE 3u   /* sent final 0x2042(1) or 0x2042(0) */

#define VENICE_BT_SCAN_RX_PASS      0   /* unrelated event; process normally */
#define VENICE_BT_SCAN_RX_SEND_NEXT 1   /* internal CC absorbed; send next_cmd */
#define VENICE_BT_SCAN_RX_DELIVER   2   /* final CC rewritten to original; deliver */

#define VENICE_BT_SCAN_TIMEOUT_NS   (2000ULL * 1000000ULL) /* 2 s bound so dropped scan CC never stalls 0x0401/0x0419 */
#define VENICE_BT_TX_RETRY_TIMEOUT_NS (2000ULL * 1000000ULL) /* 2 s bound for transient EBUSY on V1 BTSPI hbuf */
#define VENICE_BT_EBUSY             16 /* Darwin XNU EBUSY; avoids sys/errno.h dependency in host tests */

#define VENICE_BT_TX_RETRY_IDLE     0
#define VENICE_BT_TX_RETRY_WAIT     1
#define VENICE_BT_TX_RETRY_SENT     2
#define VENICE_BT_TX_RETRY_DROP     3

#define VENICE_BT_TX_KIND_PASS      0u
#define VENICE_BT_TX_KIND_SCAN      1u  /* 0xfe3a start or intermediate step (scan_command) */
#define VENICE_BT_TX_KIND_XLAT      2u  /* 0xfe37/0xfe29 translated HCI command */

struct bt_tx_retry {
	unsigned len;
	uint64_t started_ns;
	uint32_t tries;
	uint8_t  kind;
	uint8_t  xlat_slot;
	uint16_t xlat_asked;
	uint16_t xlat_sent;
};

struct bt_adv_retry {
	uint8_t  cmd[16];
	unsigned len;
	uint64_t started_ns;
	uint32_t tries;
};

struct venice_bt_scan_seq {
	uint8_t state;
	bool tried_stop;
	bool want_enable;
	uint16_t original;
	uint8_t params_cmd[24];
	unsigned params_len;
	uint8_t enable_cmd[10];
	unsigned enable_len;
};

struct venice_bt_session {
	uint32_t generation;
	struct { uint16_t sent, asked; } pending[VENICE_BT_PENDING];
	struct bt_adv adv;
	uint8_t held[64];
	unsigned held_length;
	uint16_t last_opcode;
	uint8_t vendor_sub;
	bool le_scan_enabled;
	bool pending_scan_en_valid;
	bool pending_scan_en_val;
	uint64_t scan_started_ns;
	struct venice_bt_scan_seq scan;
	struct bt_cle_stats cle;
	struct bt_scan_live_stats scan_live;
	struct bt_audio_watch audio;
	struct bt_classic_diag cd;
	struct bt_airpods_state ap;
	struct bt_tx_retry tx_retry;
	struct bt_adv_retry adv_retry;
	struct venice_bt_wifi_coex wifi_coex;
};

static inline void
venice_bt_reset_session(struct venice_bt_session *s, uint32_t generation)
{
	if (s->generation != generation) {
		memset(s, 0, sizeof(*s));
		bt_ap_reset(&s->ap);
		s->generation = generation;
	}
}

static inline void
venice_bt_begin_command(struct venice_bt_session *s, uint32_t generation,
    const uint8_t *cmd, unsigned length)
{
	uint16_t op = bt_opcode(cmd, length);
	if (s->generation != generation || op == 0x0c03) {
		memset(s, 0, sizeof(*s));
		bt_ap_reset(&s->ap);
		s->generation = generation;
	}
	if (op != 0) {
		s->last_opcode = op;
		s->vendor_sub = (op >= 0xfc00 && length >= 5) ? cmd[4] : 0;
		bt_cd_track_cmd(&s->cd, cmd, length);
	}
}

static inline unsigned
venice_bt_write_scan_disable(uint8_t *out, unsigned room)
{
	if (room < 10u) {
		return 0u;
	}
	memset(out, 0, 10u);
	out[0] = BT_H4_COMMAND;
	out[1] = 0x42;
	out[2] = 0x20;
	out[3] = 6;
	return 10u;
}

/*
 * Start a 1..3-step HCI extended scan sequence for 0xfe3a.
 * Returns the length of the first HCI command written into FIRST_CMD, or 0 on error.
 */
static inline unsigned
venice_bt_scan_start(struct venice_bt_session *s, const struct bt_atomic_scan *req,
    uint8_t *first_cmd, unsigned room)
{
	if (req->enable_len == 0u || req->enable_len > sizeof(s->scan.enable_cmd)) {
		return 0u;
	}
	if (req->has_params && (req->params_len == 0u || req->params_len > sizeof(s->scan.params_cmd))) {
		return 0u;
	}
	memset(&s->scan, 0, sizeof(s->scan));
	s->scan.original = req->original;
	memcpy(s->scan.enable_cmd, req->enable_cmd, req->enable_len);
	s->scan.enable_len = req->enable_len;

	if (!req->has_params) {
		if (room < s->scan.enable_len) {
			return 0u;
		}
		s->scan.want_enable = false;
		s->scan.state = VENICE_BT_SCAN_WAIT_ENABLE;
		memcpy(first_cmd, s->scan.enable_cmd, s->scan.enable_len);
		return s->scan.enable_len;
	}

	s->scan.want_enable = true;
	memcpy(s->scan.params_cmd, req->params_cmd, req->params_len);
	s->scan.params_len = req->params_len;

	if (s->le_scan_enabled) {
		unsigned n = venice_bt_write_scan_disable(first_cmd, room);

		if (n == 0u) {
			return 0u;
		}
		s->scan.tried_stop = true;
		s->scan.state = VENICE_BT_SCAN_WAIT_STOP;
		return n;
	}
	if (room < s->scan.params_len) {
		return 0u;
	}
	s->scan.tried_stop = false;
	s->scan.state = VENICE_BT_SCAN_WAIT_PARAMS;
	memcpy(first_cmd, s->scan.params_cmd, s->scan.params_len);
	return s->scan.params_len;
}

/*
 * Advance an in-flight 0xfe3a sequence on a packet received from the controller.
 * Unrelated events (e.g. LE Extended Advertising Reports) return VENICE_BT_SCAN_RX_PASS.
 */
static inline int
venice_bt_scan_on_rx(struct venice_bt_session *s, uint8_t *rx, unsigned rx_len,
    uint8_t *next_cmd, unsigned next_room, unsigned *next_len)
{
	uint16_t op;
	uint8_t st;
	bool is_cc;

	if (s->scan.state == VENICE_BT_SCAN_IDLE || rx_len < 7u || rx[0] != BT_H4_EVENT) {
		return VENICE_BT_SCAN_RX_PASS;
	}
	if (rx[1] == 0x0e) {
		is_cc = true;
		op = (uint16_t)(rx[4] | ((unsigned)rx[5] << 8));
		st = rx[6];
	} else if (rx[1] == 0x0f) {
		is_cc = false;
		op = (uint16_t)(rx[5] | ((unsigned)rx[6] << 8));
		st = rx[3];
	} else {
		return VENICE_BT_SCAN_RX_PASS;
	}

	switch (s->scan.state) {
	case VENICE_BT_SCAN_WAIT_STOP:
		if (op != 0x2042) {
			return VENICE_BT_SCAN_RX_PASS;
		}
		s->le_scan_enabled = false;
		if (next_room < s->scan.params_len) {
			(void)bt_untranslate(rx, rx_len, 0x2042, s->scan.original);
			s->scan.state = VENICE_BT_SCAN_IDLE;
			return VENICE_BT_SCAN_RX_DELIVER;
		}
		memcpy(next_cmd, s->scan.params_cmd, s->scan.params_len);
		*next_len = s->scan.params_len;
		s->scan.state = VENICE_BT_SCAN_WAIT_PARAMS;
		return VENICE_BT_SCAN_RX_SEND_NEXT;

	case VENICE_BT_SCAN_WAIT_PARAMS:
		if (op != 0x2041) {
			return VENICE_BT_SCAN_RX_PASS;
		}
		if (st == 0x00 && is_cc && next_room >= s->scan.enable_len) {
			memcpy(next_cmd, s->scan.enable_cmd, s->scan.enable_len);
			*next_len = s->scan.enable_len;
			s->scan.state = VENICE_BT_SCAN_WAIT_ENABLE;
			return VENICE_BT_SCAN_RX_SEND_NEXT;
		}
		/* Self-heal once if the controller already had scanning enabled (0x0C Command Disallowed) */
		if (st == 0x0c && !s->scan.tried_stop) {
			unsigned n = venice_bt_write_scan_disable(next_cmd, next_room);

			if (n > 0u) {
				s->scan.tried_stop = true;
				s->scan.state = VENICE_BT_SCAN_WAIT_STOP;
				*next_len = n;
				return VENICE_BT_SCAN_RX_SEND_NEXT;
			}
		}
		(void)bt_untranslate(rx, rx_len, 0x2041, s->scan.original);
		s->scan.state = VENICE_BT_SCAN_IDLE;
		return VENICE_BT_SCAN_RX_DELIVER;

	case VENICE_BT_SCAN_WAIT_ENABLE:
		if (op != 0x2042) {
			return VENICE_BT_SCAN_RX_PASS;
		}
		if (s->scan.want_enable) {
			if (st == 0x00 && is_cc) {
				s->le_scan_enabled = true;
			}
		} else {
			s->le_scan_enabled = false;
			if (st == 0x0c) {
				/* Redundant LE_StopScan when already disabled: Broadcom returns 0x00 */
				if (is_cc) {
					rx[6] = 0x00;
				} else {
					rx[3] = 0x00;
				}
			}
		}
		(void)bt_untranslate(rx, rx_len, 0x2042, s->scan.original);
		s->scan.state = VENICE_BT_SCAN_IDLE;
		return VENICE_BT_SCAN_RX_DELIVER;

	default:
		s->scan.state = VENICE_BT_SCAN_IDLE;
		return VENICE_BT_SCAN_RX_PASS;
	}
}

/* Track controller LE scan state for direct or 0xfe29-translated 0x2042 commands */
static inline void
venice_bt_track_scan_tx(struct venice_bt_session *s, const uint8_t *cmd, unsigned length)
{
	uint16_t op = bt_opcode(cmd, length);

	if (op == 0x2042 && length >= 5u) {
		s->pending_scan_en_valid = true;
		s->pending_scan_en_val = (cmd[4] & 1u) != 0u;
	} else if (op == 0x0c03) {
		s->le_scan_enabled = false;
		s->pending_scan_en_valid = false;
	}
}

/* Update LE scan state from 0x2042 Command Complete (pre-untranslate) and LE Scan Timeout (0x3e/0x11) */
static inline void
venice_bt_track_scan_rx(struct venice_bt_session *s, const uint8_t *ev, unsigned length)
{
	if (length >= 4u && ev[0] == BT_H4_EVENT && ev[1] == 0x3e && ev[3] == 0x11) {
		s->le_scan_enabled = false;
		return;
	}
	if (s->pending_scan_en_valid && length >= 7u && ev[0] == BT_H4_EVENT && ev[1] == 0x0e &&
	    ev[4] == 0x42 && ev[5] == 0x20) {
		if (ev[6] == 0x00) {
			s->le_scan_enabled = s->pending_scan_en_val;
		} else if (!s->pending_scan_en_val) {
			s->le_scan_enabled = false;
		}
		s->pending_scan_en_valid = false;
	}
}

/*
 * Expire an in-flight 0xfe3a scan sequence if the controller never replied within
 * VENICE_BT_SCAN_TIMEOUT_NS, so queued Classic Inquiry (0x0401), Remote Name Request
 * (0x0419), Create Connection (0x0405), and pairing commands are never starved.
 */
static inline unsigned
venice_bt_scan_expire(struct venice_bt_session *s, uint64_t now_ns,
    uint8_t *answer, unsigned room)
{
	uint16_t orig;

	if (s->scan.state == VENICE_BT_SCAN_IDLE || s->scan_started_ns == 0u) {
		return 0u;
	}
	if (now_ns < s->scan_started_ns || (now_ns - s->scan_started_ns) < VENICE_BT_SCAN_TIMEOUT_NS) {
		return 0u;
	}
	orig = s->scan.original;
	s->scan.state = VENICE_BT_SCAN_IDLE;
	s->scan_started_ns = 0u;
	return bt_command_complete_status(answer, room, orig, 0x1f);
}

static inline bool
venice_bt_tx_retry_stash_kind(struct bt_tx_retry *r, uint8_t *buf, unsigned room,
    const uint8_t *pkt, unsigned len, uint64_t now_ns, uint8_t kind,
    uint8_t xlat_slot, uint16_t xlat_asked, uint16_t xlat_sent)
{
	if (r == NULL || buf == NULL || pkt == NULL || len == 0u || len > room) {
		return false;
	}
	memcpy(buf, pkt, len);
	r->len = len;
	r->started_ns = now_ns;
	r->tries = 1u;
	r->kind = kind;
	r->xlat_slot = xlat_slot;
	r->xlat_asked = xlat_asked;
	r->xlat_sent = xlat_sent;
	return true;
}

static inline bool
venice_bt_tx_retry_stash(struct bt_tx_retry *r, uint8_t *buf, unsigned room,
    const uint8_t *pkt, unsigned len, uint64_t now_ns)
{
	return venice_bt_tx_retry_stash_kind(r, buf, room, pkt, len, now_ns,
	    VENICE_BT_TX_KIND_PASS, 0u, 0u, 0u);
}

static inline int
venice_bt_tx_retry_complete(struct bt_tx_retry *r, int rc, uint64_t now_ns)
{
	if (r == NULL || r->len == 0u) {
		return VENICE_BT_TX_RETRY_IDLE;
	}
	if (rc == 0) {
		r->len = 0u;
		r->started_ns = 0u;
		r->tries = 0u;
		return VENICE_BT_TX_RETRY_SENT;
	}
	if (rc == VENICE_BT_EBUSY && now_ns >= r->started_ns &&
	    (now_ns - r->started_ns) < VENICE_BT_TX_RETRY_TIMEOUT_NS) {
		r->tries++;
		return VENICE_BT_TX_RETRY_WAIT;
	}
	r->len = 0u;
	r->started_ns = 0u;
	r->tries = 0u;
	return VENICE_BT_TX_RETRY_DROP;
}

static inline bool
venice_bt_adv_retry_stash(struct bt_adv_retry *a, const uint8_t *cmd, unsigned len, uint64_t now_ns)
{
	if (a == NULL || cmd == NULL || len == 0u || len > sizeof(a->cmd)) {
		return false;
	}
	memcpy(a->cmd, cmd, len);
	a->len = len;
	a->started_ns = now_ns;
	a->tries = 1u;
	return true;
}

static inline int
venice_bt_adv_retry_complete(struct bt_adv_retry *a, int rc, uint64_t now_ns)
{
	if (a == NULL || a->len == 0u) {
		return VENICE_BT_TX_RETRY_IDLE;
	}
	if (rc == 0) {
		a->len = 0u;
		a->started_ns = 0u;
		a->tries = 0u;
		return VENICE_BT_TX_RETRY_SENT;
	}
	if (rc == VENICE_BT_EBUSY && now_ns >= a->started_ns &&
	    (now_ns - a->started_ns) < VENICE_BT_TX_RETRY_TIMEOUT_NS) {
		a->tries++;
		return VENICE_BT_TX_RETRY_WAIT;
	}
	a->len = 0u;
	a->started_ns = 0u;
	a->tries = 0u;
	return VENICE_BT_TX_RETRY_DROP;
}

/* bt_ring_take advances only the scratch cursor. Commit the cursor to
 * the real ring only when Skywalk accepts ownership of the packet. */
static inline bool
venice_bt_stage_rx(const struct bt_ring *ring, struct bt_ring *next,
    uint8_t *dst, unsigned room)
{
	unsigned n = bt_ring_next(ring);
	if (!n || n > ring->count || n > room || !dst) {
		return false;
	}
	*next = *ring;
	return bt_ring_take(next, dst) == n;
}
#endif
