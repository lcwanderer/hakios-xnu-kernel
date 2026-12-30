/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Bounded Classic BR/EDR + L2CAP diagnostics for bt_host_v12 (row 847).
 *
 * Pure: no hardware, no locks, no heap allocation; host-testable under -O2 and ASan/UBSan.
 * All formatted lines are strictly <= 148 B (BT_CD_LINE_MAX = 149 including NUL).
 * Zero emission while idle or on BLE-only traffic (except low-frequency 0x05 disconnect
 * and bounded 4-line VENICE-BT-SCAN-PAR on 0xfe3a -> 0x2041 translation).
 */
#ifndef VENICE_BT_CLASSIC_DIAG_H
#define VENICE_BT_CLASSIC_DIAG_H

#include <stdbool.h>
#include <stdint.h>
#ifndef KERNEL
#include <stdio.h>
#endif
#include <string.h>

#include "bt_hci.h"

#define BT_CD_MAX_HANDLES   8u
#define BT_CD_MAX_L2CAP     16u
#define BT_CD_LINE_CAP      24u
#define BT_CD_ACL_CAP       8u
#define BT_CD_EVT_CAP       24u
#define BT_CD_L2_CAP        32u
#define BT_CD_LNK_CAP       12u
#define BT_CD_SCAN_PAR_CAP  4u
#define BT_CD_LINE_MAX      149u /* <= 148 payload chars + NUL */

struct bt_cd_handle_slot {
	uint16_t handle;
	uint8_t  lines;
	uint8_t  acl_tx;
	uint8_t  acl_rx;
	uint8_t  evts;
	uint8_t  l2_lines;
	uint8_t  lnk_lines;
	uint32_t nocp;
	bool     active;
};

struct bt_cd_l2_slot {
	uint16_t handle;
	uint16_t psm;
	uint16_t opener_cid;
	uint16_t peer_cid;
	uint8_t  id;
	bool     opened_tx;
	bool     used;
};

struct bt_classic_diag {
	struct bt_cd_handle_slot br[BT_CD_MAX_HANDLES];
	struct bt_cd_l2_slot     l2[BT_CD_MAX_L2CAP];
	uint16_t last_cmd;
	uint16_t last_vsc_op;
	uint8_t  last_vsc_sub;
	uint8_t  br_count;
	uint8_t  last_br_slot;
	uint8_t  scan_par_lines;
};

static inline uint16_t
bt_cd_le16(const uint8_t *p)
{
	return (uint16_t)((unsigned)p[0] | ((unsigned)p[1] << 8));
}

static inline int
bt_cd_find_br(const struct bt_classic_diag *d, uint16_t handle)
{
	for (unsigned i = 0u; i < BT_CD_MAX_HANDLES; i++) {
		if (d->br[i].active && d->br[i].handle == handle) {
			return (int)i;
		}
	}
	return -1;
}

static inline void
bt_cd_forget_l2(struct bt_classic_diag *d, uint16_t handle)
{
	for (unsigned i = 0u; i < BT_CD_MAX_L2CAP; i++) {
		if (d->l2[i].used && d->l2[i].handle == handle) {
			d->l2[i].used = false;
		}
	}
}

static inline bool
bt_cd_consume_slot(struct bt_classic_diag *d, int slot)
{
	if (d == NULL || slot < 0 || (unsigned)slot >= BT_CD_MAX_HANDLES || !d->br[slot].active) {
		return false;
	}
	if (d->br[slot].lines >= BT_CD_LINE_CAP) {
		return false;
	}
	d->br[slot].lines++;
	return true;
}

static inline bool
bt_cd_consume_any(struct bt_classic_diag *d)
{
	if (d == NULL || d->br_count == 0u) {
		return false;
	}
	if (d->last_br_slot < BT_CD_MAX_HANDLES && d->br[d->last_br_slot].active) {
		return bt_cd_consume_slot(d, (int)d->last_br_slot);
	}
	for (unsigned i = 0u; i < BT_CD_MAX_HANDLES; i++) {
		if (d->br[i].active) {
			d->last_br_slot = (uint8_t)i;
			return bt_cd_consume_slot(d, (int)i);
		}
	}
	return false;
}

static inline unsigned
bt_cd_finalize_line(char *out, unsigned room, int n)
{
	if (out == NULL || room == 0u || n <= 0) {
		return 0u;
	}
	if ((unsigned)n >= room) {
		out[room - 1u] = '\0';
		return room - 1u;
	}
	return (unsigned)n;
}

static inline void
bt_cd_track_cmd(struct bt_classic_diag *d, const uint8_t *cmd, unsigned len)
{
	uint16_t op;

	if (d == NULL || cmd == NULL || len < 4u || cmd[0] != BT_H4_COMMAND) {
		return;
	}
	op = bt_opcode(cmd, len);
	if (op == 0u) {
		return;
	}
	d->last_cmd = op;
	if ((op >> 10) == 0x3fu) {
		d->last_vsc_op = op;
		d->last_vsc_sub = len >= 5u ? cmd[4] : 0u;
	}
}

static inline void
bt_cd_on_conn_complete(struct bt_classic_diag *d, const uint8_t *ev, unsigned len)
{
	uint16_t raw_h, handle;
	int slot;

	if (d == NULL || ev == NULL || len != 14u || ev[0] != BT_H4_EVENT ||
	    ev[1] != 0x03u || ev[2] != 11u || ev[3] != 0x00u || ev[12] != 0x01u) {
		return;
	}
	raw_h = bt_cd_le16(ev + 4);
	handle = raw_h & 0x0fffu;
	if (handle > 0x0effu || raw_h == 0x2edcu) {
		return;
	}
	bt_cd_forget_l2(d, handle);
	slot = bt_cd_find_br(d, handle);
	if (slot < 0) {
		for (unsigned i = 0u; i < BT_CD_MAX_HANDLES; i++) {
			if (!d->br[i].active) {
				slot = (int)i;
				d->br_count++;
				break;
			}
		}
		if (slot < 0) {
			slot = 0;
			bt_cd_forget_l2(d, d->br[0].handle);
		}
	}
	d->br[slot].handle = handle;
	d->br[slot].lines = 0u;
	d->br[slot].acl_tx = 0u;
	d->br[slot].acl_rx = 0u;
	d->br[slot].evts = 0u;
	d->br[slot].l2_lines = 0u;
	d->br[slot].lnk_lines = 0u;
	d->br[slot].nocp = 0u;
	d->br[slot].active = true;
	d->last_br_slot = (uint8_t)slot;
}

/* Tracks Number_Of_Completed_Packets (0x13) per active BR/EDR handle without log spam. */
static inline void
bt_cd_on_nocp(struct bt_classic_diag *d, const uint8_t *ev, unsigned len)
{
	unsigned num;

	if (d == NULL || d->br_count == 0u || ev == NULL || len < 4u ||
	    ev[0] != BT_H4_EVENT || ev[1] != 0x13u || bt_h4_length(ev, len) != len) {
		return;
	}
	num = ev[3];
	if (num == 0u || ev[2] < 1u + 4u * num) {
		return;
	}
	for (unsigned i = 0u; i < num; i++) {
		uint16_t h = bt_cd_le16(ev + 4u + 2u * i) & 0x0fffu;
		uint16_t cnt = bt_cd_le16(ev + 4u + 2u * num + 2u * i);
		int slot = bt_cd_find_br(d, h);
		if (slot >= 0) {
			d->br[slot].nocp += (uint32_t)cnt;
		}
	}
}

/* Always formats VENICE-BT-DISC on HCI_Disconnection_Complete (0x05), independent of line cap. */
static inline unsigned
bt_cd_on_disconnect(struct bt_classic_diag *d, const uint8_t *ev, unsigned len,
    uint32_t acl_tx, uint32_t acl_rx, char *out, unsigned room)
{
	uint8_t st, rsn;
	uint16_t handle;
	uint32_t nocp = 0u;
	int slot;
	int n;

	if (d == NULL || ev == NULL || len != 7u || ev[0] != BT_H4_EVENT ||
	    ev[1] != 0x05u || ev[2] != 4u) {
		return 0u;
	}
	st = ev[3];
	handle = bt_cd_le16(ev + 4) & 0x0fffu;
	rsn = ev[6];
	slot = bt_cd_find_br(d, handle);
	if (slot >= 0) {
		nocp = d->br[slot].nocp;
	}
	if (st == 0x00u) {
		if (slot >= 0) {
			d->br[slot].active = false;
			d->br[slot].lines = 0u;
			d->br[slot].acl_tx = 0u;
			d->br[slot].acl_rx = 0u;
			d->br[slot].evts = 0u;
			d->br[slot].l2_lines = 0u;
			d->br[slot].lnk_lines = 0u;
			d->br[slot].nocp = 0u;
			if (d->br_count > 0u) {
				d->br_count--;
			}
		}
		bt_cd_forget_l2(d, handle);
	}
	if (room > BT_CD_LINE_MAX) {
		room = BT_CD_LINE_MAX;
	}
	n = snprintf(out, room,
	    "VENICE-BT-DISC: h=0x%04x st=0x%02x rsn=0x%02x acl=%u/%u nocp=%u last_cmd=0x%04x last_vsc=0x%04x/%02x",
	    (unsigned)handle, (unsigned)st, (unsigned)rsn, acl_tx, acl_rx, nocp,
	    (unsigned)d->last_cmd, (unsigned)d->last_vsc_op, (unsigned)d->last_vsc_sub);
	return bt_cd_finalize_line(out, room, n);
}

/* Emits VENICE-BT-ERR on non-zero 0x0e / 0x0f only while a Classic BR/EDR handle is active. */
static inline unsigned
bt_cd_on_cmd_ev(struct bt_classic_diag *d, const uint8_t *ev, unsigned len,
    char *out, unsigned room)
{
	uint16_t op;
	uint8_t st;
	int n;

	if (d == NULL || d->br_count == 0u || ev == NULL || ev[0] != BT_H4_EVENT || len < 7u) {
		return 0u;
	}
	if (ev[1] == 0x0eu && ev[2] >= 4u && len >= 3u + (unsigned)ev[2]) {
		op = bt_cd_le16(ev + 4);
		st = ev[6];
	} else if (ev[1] == 0x0fu && ev[2] == 4u && len == 7u) {
		op = bt_cd_le16(ev + 5);
		st = ev[3];
	} else {
		return 0u;
	}
	if (st == 0x00u || !bt_cd_consume_any(d)) {
		return 0u;
	}
	if (room > BT_CD_LINE_MAX) {
		room = BT_CD_LINE_MAX;
	}
	n = snprintf(out, room, "VENICE-BT-ERR: ev=0x%02x op=0x%04x st=0x%02x",
	    (unsigned)ev[1], (unsigned)op, (unsigned)st);
	return bt_cd_finalize_line(out, room, n);
}

/* Emits VENICE-BT-VSC when bt_host locally answers a vendor command (OGF 0x3f) during active BR/EDR. */
static inline unsigned
bt_cd_on_local_vsc(struct bt_classic_diag *d, const uint8_t *cmd, unsigned cmd_len,
    const uint8_t *ev, unsigned ev_len, char *out, unsigned room)
{
	uint16_t op;
	uint8_t sub, st;
	unsigned pay_len;
	int n;

	if (d == NULL || d->br_count == 0u || cmd == NULL || ev == NULL ||
	    cmd_len < 4u || ev_len < 7u) {
		return 0u;
	}
	op = bt_opcode(cmd, cmd_len);
	if ((op >> 10) != 0x3fu || !bt_cd_consume_any(d)) {
		return 0u;
	}
	sub = cmd_len >= 5u ? cmd[4] : 0u;
	st = ev[6];
	pay_len = ev_len - 7u;
	if (room > BT_CD_LINE_MAX) {
		room = BT_CD_LINE_MAX;
	}
	n = snprintf(out, room, "VENICE-BT-VSC: op=0x%04x sub=0x%02x len=%u st=0x%02x",
	    (unsigned)op, (unsigned)sub, pay_len, (unsigned)st);
	return bt_cd_finalize_line(out, room, n);
}

/* Emits VENICE-BT-AUTH strictly for Classic pairing/auth/encryption TX cmds while BR/EDR is active. */
static inline unsigned
bt_cd_on_auth_tx(struct bt_classic_diag *d, const uint8_t *cmd, unsigned len,
    char *out, unsigned room)
{
	uint16_t op;
	bool is_auth;
	int n;

	if (d == NULL || d->br_count == 0u || cmd == NULL || len < 4u ||
	    cmd[0] != BT_H4_COMMAND || bt_h4_length(cmd, len) != len) {
		return 0u;
	}
	op = bt_opcode(cmd, len);
	is_auth = (op >= 0x040bu && op <= 0x040eu) || op == 0x0411u || op == 0x0413u ||
	    (op >= 0x042bu && op <= 0x0430u) || op == 0x0433u || op == 0x0434u;
	if (!is_auth || !bt_cd_consume_any(d)) {
		return 0u;
	}
	if (room > BT_CD_LINE_MAX) {
		room = BT_CD_LINE_MAX;
	}
	n = snprintf(out, room, "VENICE-BT-AUTH: dir=tx id=0x%04x st=0x00", (unsigned)op);
	return bt_cd_finalize_line(out, room, n);
}

/* Emits VENICE-BT-LNK for post-connect Link Control/Policy cmds (0x040f/0x041b..0x041d/0x080d). */
static inline unsigned
bt_cd_on_lnk_tx(struct bt_classic_diag *d, const uint8_t *cmd, unsigned len,
    char *out, unsigned room)
{
	uint16_t op;
	int slot = -1;
	int n;

	if (d == NULL || d->br_count == 0u || cmd == NULL || len < 6u ||
	    cmd[0] != BT_H4_COMMAND || bt_h4_length(cmd, len) != len) {
		return 0u;
	}
	op = bt_opcode(cmd, len);
	if (op != 0x040fu && op != 0x041bu && op != 0x041cu && op != 0x041du && op != 0x080du) {
		return 0u;
	}
	slot = bt_cd_find_br(d, bt_cd_le16(cmd + 4) & 0x0fffu);
	if (slot < 0) {
		if (d->last_br_slot < BT_CD_MAX_HANDLES && d->br[d->last_br_slot].active) {
			slot = (int)d->last_br_slot;
		} else {
			return 0u;
		}
	}
	if (d->br[slot].lnk_lines >= BT_CD_LNK_CAP) {
		return 0u;
	}
	d->br[slot].lnk_lines++;
	if (room > BT_CD_LINE_MAX) {
		room = BT_CD_LINE_MAX;
	}
	n = snprintf(out, room, "VENICE-BT-LNK: dir=tx id=0x%04x h=0x%04x",
	    (unsigned)op, (unsigned)d->br[slot].handle);
	return bt_cd_finalize_line(out, room, n);
}

/* Emits VENICE-BT-AUTH on Classic pairing/auth RX events while BR/EDR is active. */
static inline unsigned
bt_cd_on_auth_rx(struct bt_classic_diag *d, const uint8_t *ev, unsigned len,
    char *out, unsigned room)
{
	uint8_t code, st = 0x00u;
	int n;

	if (d == NULL || d->br_count == 0u || ev == NULL || len < 3u ||
	    ev[0] != BT_H4_EVENT || bt_h4_length(ev, len) != len) {
		return 0u;
	}
	code = ev[1];
	if (!(code == 0x06u || code == 0x08u || (code >= 0x16u && code <= 0x18u) ||
	    (code >= 0x31u && code <= 0x36u) || code == 0x3bu || code == 0x59u)) {
		return 0u;
	}
	if ((code == 0x06u || code == 0x08u || code == 0x36u || code == 0x59u) && len >= 4u) {
		st = ev[3];
	}
	if (!bt_cd_consume_any(d)) {
		return 0u;
	}
	if (room > BT_CD_LINE_MAX) {
		room = BT_CD_LINE_MAX;
	}
	n = snprintf(out, room, "VENICE-BT-AUTH: dir=rx id=0x%04x st=0x%02x",
	    (unsigned)code, (unsigned)st);
	return bt_cd_finalize_line(out, room, n);
}

static inline void
bt_cd_hex16(const uint8_t *p, unsigned len, char out[33])
{
	static const char hd[] = "0123456789abcdef";
	unsigned n = len > 16u ? 16u : len;

	if (n == 0u || p == NULL) {
		out[0] = 'n'; out[1] = 'o'; out[2] = 'n'; out[3] = 'e'; out[4] = '\0';
		return;
	}
	for (unsigned i = 0u; i < n; i++) {
		out[i * 2u] = hd[(p[i] >> 4) & 0xfu];
		out[i * 2u + 1u] = hd[p[i] & 0xfu];
	}
	out[n * 2u] = '\0';
}

/*
 * Emits VENICE-BT-ACL-TX / VENICE-BT-ACL-RX with first 16 B hex for the first 8 ACL
 * packets each direction on an active Classic BR/EDR handle.
 */
static inline unsigned
bt_cd_on_acl(struct bt_classic_diag *d, bool tx, const uint8_t *p, unsigned len,
    char *out, unsigned room)
{
	uint16_t hdr, handle, pb;
	int slot;
	unsigned idx;
	char hex[33];
	int n;

	if (d == NULL || d->br_count == 0u || p == NULL || len < 5u ||
	    p[0] != BT_H4_ACL || bt_h4_length(p, len) != len) {
		return 0u;
	}
	hdr = bt_cd_le16(p + 1);
	handle = hdr & 0x0fffu;
	pb = (hdr >> 12) & 0x3u;
	if (handle > 0x0effu || hdr == 0x2edcu) {
		return 0u;
	}
	slot = bt_cd_find_br(d, handle);
	if (slot < 0) {
		return 0u;
	}
	if (tx) {
		if (d->br[slot].acl_tx >= BT_CD_ACL_CAP) {
			return 0u;
		}
		idx = ++d->br[slot].acl_tx;
	} else {
		if (d->br[slot].acl_rx >= BT_CD_ACL_CAP) {
			return 0u;
		}
		idx = ++d->br[slot].acl_rx;
	}
	bt_cd_hex16(p, len, hex);
	if (room > BT_CD_LINE_MAX) {
		room = BT_CD_LINE_MAX;
	}
	n = snprintf(out, room, "VENICE-BT-ACL-%s: h=0x%04x n=%u len=%u pb=%u hex=%s",
	    tx ? "TX" : "RX", (unsigned)handle, idx, len, (unsigned)pb, hex);
	return bt_cd_finalize_line(out, room, n);
}

/*
 * Emits VENICE-BT-EVT for Classic link/feature/pairing/controller-health events
 * (0x06, 0x08, 0x0b, 0x0c, 0x10, 0x16..0x18, 0x1a, 0x1b, 0x1d, 0x23, 0x30..0x36, 0x3b, 0x3d, 0x59)
 * while a BR/EDR handle is active, using a dedicated per-handle budget (BT_CD_EVT_CAP).
 */
static inline unsigned
bt_cd_on_evt(struct bt_classic_diag *d, const uint8_t *ev, unsigned len,
    char *out, unsigned room)
{
	uint8_t code, st = 0x00u;
	uint16_t handle = 0u;
	int slot = -1;
	int n;

	if (d == NULL || d->br_count == 0u || ev == NULL || len < 3u ||
	    ev[0] != BT_H4_EVENT || bt_h4_length(ev, len) != len) {
		return 0u;
	}
	code = ev[1];
	if (!(code == 0x06u || code == 0x08u || code == 0x0bu || code == 0x0cu ||
	    code == 0x10u || (code >= 0x16u && code <= 0x18u) || code == 0x1au ||
	    code == 0x1bu || code == 0x1du || code == 0x23u || code == 0x30u ||
	    (code >= 0x31u && code <= 0x36u) || code == 0x3bu || code == 0x3du ||
	    code == 0x59u)) {
		return 0u;
	}
	if ((code == 0x06u || code == 0x08u || code == 0x0bu || code == 0x0cu ||
	    code == 0x1du || code == 0x23u || code == 0x30u || code == 0x59u) && len >= 6u) {
		st = ev[3];
		handle = bt_cd_le16(ev + 4) & 0x0fffu;
		slot = bt_cd_find_br(d, handle);
	} else if (code == 0x1bu && len >= 5u) {
		handle = bt_cd_le16(ev + 3) & 0x0fffu;
		st = len >= 6u ? ev[5] : 0u;
		slot = bt_cd_find_br(d, handle);
	} else if ((code == 0x10u || code == 0x1au || code == 0x36u) && len >= 4u) {
		st = ev[3];
	}
	if (slot < 0) {
		if (d->last_br_slot < BT_CD_MAX_HANDLES && d->br[d->last_br_slot].active) {
			slot = (int)d->last_br_slot;
		} else {
			for (unsigned i = 0u; i < BT_CD_MAX_HANDLES; i++) {
				if (d->br[i].active) {
					slot = (int)i;
					d->last_br_slot = (uint8_t)i;
					break;
				}
			}
		}
	}
	if (slot < 0 || d->br[slot].evts >= BT_CD_EVT_CAP) {
		return 0u;
	}
	d->br[slot].evts++;
	if (room > BT_CD_LINE_MAX) {
		room = BT_CD_LINE_MAX;
	}
	n = snprintf(out, room, "VENICE-BT-EVT: ev=0x%02x st=0x%02x h=0x%04x len=%u",
	    (unsigned)code, (unsigned)st, (unsigned)handle, len);
	return bt_cd_finalize_line(out, room, n);
}

/*
 * Bounded (<= 4 lines) diagnostic of translated 0xfe3a -> 0x2041 scan interval/window
 * so live logs immediately show LE duty cycle during Classic BR/EDR paging/SDP.
 */
static inline unsigned
bt_cd_on_scan_par(struct bt_classic_diag *d, const uint8_t *params_cmd, unsigned len,
    char *out, unsigned room)
{
	uint8_t own, fp, phys, stype;
	uint16_t ival, win;
	int n;

	if (d == NULL || d->scan_par_lines >= BT_CD_SCAN_PAR_CAP || params_cmd == NULL ||
	    len < 12u || params_cmd[0] != BT_H4_COMMAND || bt_opcode(params_cmd, len) != 0x2041u) {
		return 0u;
	}
	own = params_cmd[4];
	fp = params_cmd[5];
	phys = params_cmd[6];
	stype = params_cmd[7];
	ival = bt_cd_le16(params_cmd + 8);
	win = bt_cd_le16(params_cmd + 10);
	d->scan_par_lines++;
	if (room > BT_CD_LINE_MAX) {
		room = BT_CD_LINE_MAX;
	}
	n = snprintf(out, room,
	    "VENICE-BT-SCAN-PAR: own=%u fp=%u phys=0x%x type=%u ival=0x%04x win=0x%04x br=%u",
	    (unsigned)own, (unsigned)fp, (unsigned)phys, (unsigned)stype,
	    (unsigned)ival, (unsigned)win, (unsigned)d->br_count);
	return bt_cd_finalize_line(out, room, n);
}

static inline uint16_t
bt_cd_l2_find_mtu(const uint8_t *opts, unsigned olen)
{
	unsigned off = 0u;

	while (off + 2u <= olen) {
		uint8_t otype = opts[off] & 0x7fu;
		uint8_t osize = opts[off + 1u];
		if (osize > olen - (off + 2u)) {
			break;
		}
		if (otype == 0x01u && osize == 2u) {
			return bt_cd_le16(opts + off + 2u);
		}
		off += 2u + osize;
	}
	return 0u;
}

/*
 * Parses Classic L2CAP signaling (cid=0x0001) for ConnReq (0x02), ConnRsp (0x03),
 * ConfigReq (0x04), ConfigRsp (0x05), DisconnReq (0x06), DisconnRsp (0x07),
 * InfoReq (0x0a), and InfoRsp (0x0b) on an active BR/EDR handle.
 */
static inline unsigned
bt_cd_on_l2cap(struct bt_classic_diag *d, bool tx, const uint8_t *p, unsigned len,
    char out[][BT_CD_LINE_MAX], unsigned max_lines)
{
	uint16_t hdr, handle, pb, l2_len, cid;
	int br_slot;
	const uint8_t *sig;
	unsigned rem, emitted = 0u;

	if (d == NULL || d->br_count == 0u || p == NULL || len < 9u ||
	    p[0] != BT_H4_ACL || bt_h4_length(p, len) != len || max_lines == 0u) {
		return 0u;
	}
	hdr = bt_cd_le16(p + 1);
	handle = hdr & 0x0fffu;
	pb = (hdr >> 12) & 0x3u;
	if (handle > 0x0effu || hdr == 0x2edcu || (pb != 0x00u && pb != 0x02u)) {
		return 0u;
	}
	br_slot = bt_cd_find_br(d, handle);
	if (br_slot < 0) {
		return 0u;
	}
	l2_len = bt_cd_le16(p + 5);
	cid = bt_cd_le16(p + 7);
	if (cid != 0x0001u || l2_len > len - 9u) {
		return 0u;
	}
	sig = p + 9u;
	rem = l2_len;
	while (rem >= 4u) {
		uint8_t code = sig[0];
		uint8_t id = sig[1];
		unsigned slen = bt_cd_le16(sig + 2);
		const uint8_t *b = sig + 4u;
		uint16_t psm = 0u, scid = 0u, dcid = 0u, res = 0u, extra = 0u;
		bool emit = false;
		bool is_cfg = false;
		bool is_info = false;

		if (slen > rem - 4u) {
			break;
		}
		if (code == 0x02u && slen == 4u) {
			psm = bt_cd_le16(b);
			scid = bt_cd_le16(b + 2);
			if (id != 0u) {
				struct bt_cd_l2_slot *slot = NULL;
				for (unsigned i = 0u; i < BT_CD_MAX_L2CAP; i++) {
					struct bt_cd_l2_slot *c = &d->l2[i];
					if (!c->used && slot == NULL) {
						slot = c;
					}
					if (c->used && c->handle == handle && c->opened_tx == tx &&
					    (c->opener_cid == scid || (c->peer_cid == 0u && c->id == id))) {
						slot = c;
						break;
					}
				}
				if (slot != NULL) {
					*slot = (struct bt_cd_l2_slot){
						.handle = handle,
						.psm = psm,
						.opener_cid = scid,
						.peer_cid = 0u,
						.id = id,
						.opened_tx = tx,
						.used = true,
					};
				}
			}
			emit = true;
		} else if (code == 0x03u && slen == 8u) {
			dcid = bt_cd_le16(b);
			scid = bt_cd_le16(b + 2);
			res = bt_cd_le16(b + 4);
			for (unsigned i = 0u; i < BT_CD_MAX_L2CAP; i++) {
				struct bt_cd_l2_slot *c = &d->l2[i];
				if (!c->used || c->handle != handle || c->opened_tx == tx ||
				    c->id != id || c->opener_cid != scid) {
					continue;
				}
				psm = c->psm;
				if (res == 0u && dcid >= 0x40u) {
					c->peer_cid = dcid;
				} else if (res != 1u) {
					c->used = false;
				}
				break;
			}
			emit = true;
		} else if (code == 0x04u && slen >= 4u) {
			dcid = bt_cd_le16(b);
			extra = bt_cd_l2_find_mtu(b + 4u, slen - 4u);
			for (unsigned i = 0u; i < BT_CD_MAX_L2CAP; i++) {
				const struct bt_cd_l2_slot *c = &d->l2[i];
				if (c->used && c->handle == handle &&
				    ((c->opened_tx == tx && c->peer_cid == dcid) ||
				     (c->opened_tx != tx && c->opener_cid == dcid))) {
					psm = c->psm;
					break;
				}
			}
			is_cfg = true;
			emit = true;
		} else if (code == 0x05u && slen >= 6u) {
			scid = bt_cd_le16(b);
			res = bt_cd_le16(b + 4u);
			extra = bt_cd_l2_find_mtu(b + 6u, slen - 6u);
			for (unsigned i = 0u; i < BT_CD_MAX_L2CAP; i++) {
				const struct bt_cd_l2_slot *c = &d->l2[i];
				if (c->used && c->handle == handle &&
				    ((c->opened_tx == tx && c->peer_cid == scid) ||
				     (c->opened_tx != tx && c->opener_cid == scid))) {
					psm = c->psm;
					break;
				}
			}
			is_cfg = true;
			emit = true;
		} else if ((code == 0x06u || code == 0x07u) && slen == 4u) {
			dcid = bt_cd_le16(b);
			scid = bt_cd_le16(b + 2);
			for (unsigned i = 0u; i < BT_CD_MAX_L2CAP; i++) {
				struct bt_cd_l2_slot *c = &d->l2[i];
				bool init = (code == 0x06u) ? (c->opened_tx == tx) : (c->opened_tx != tx);
				if (c->used && c->handle == handle &&
				    c->opener_cid == (init ? scid : dcid) &&
				    (c->peer_cid == 0u || c->peer_cid == (init ? dcid : scid))) {
					psm = c->psm;
					c->used = false;
					break;
				}
			}
			emit = true;
		} else if (code == 0x0au && slen == 2u) {
			extra = bt_cd_le16(b);
			is_info = true;
			emit = true;
		} else if (code == 0x0bu && slen >= 4u) {
			extra = bt_cd_le16(b);
			res = bt_cd_le16(b + 2u);
			is_info = true;
			emit = true;
		}
		if (emit && emitted < max_lines && d->br[br_slot].l2_lines < BT_CD_L2_CAP) {
			int n;
			d->br[br_slot].l2_lines++;
			if (is_cfg) {
				n = snprintf(out[emitted], BT_CD_LINE_MAX,
				    "VENICE-BT-L2: dir=%s code=0x%02x psm=0x%04x scid=0x%04x dcid=0x%04x res=0x%04x mtu=%u",
				    tx ? "tx" : "rx", (unsigned)code, (unsigned)psm,
				    (unsigned)scid, (unsigned)dcid, (unsigned)res, (unsigned)extra);
			} else if (is_info) {
				n = snprintf(out[emitted], BT_CD_LINE_MAX,
				    "VENICE-BT-L2: dir=%s code=0x%02x info=0x%04x res=0x%04x",
				    tx ? "tx" : "rx", (unsigned)code, (unsigned)extra, (unsigned)res);
			} else {
				n = snprintf(out[emitted], BT_CD_LINE_MAX,
				    "VENICE-BT-L2: dir=%s code=0x%02x psm=0x%04x scid=0x%04x dcid=0x%04x res=0x%04x",
				    tx ? "tx" : "rx", (unsigned)code, (unsigned)psm,
				    (unsigned)scid, (unsigned)dcid, (unsigned)res);
			}
			if (bt_cd_finalize_line(out[emitted], BT_CD_LINE_MAX, n) > 0u) {
				emitted++;
			}
		}
		sig += 4u + slen;
		rem -= 4u + slen;
	}
	return emitted;
}

#endif /* VENICE_BT_CLASSIC_DIAG_H */
