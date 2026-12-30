/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Live Bluetooth scan/advertising RX->enqueue diagnostics and rate limiting
 * for platform/venice-defaults-v2/bt_host_v7 (row 847: bt_host.o).
 *
 * Pure: no hardware, no locks, host-testable under -O2 and ASan/UBSan.
 * Tracks Classic Inquiry (0x0401/0x0403, cancel 0x0402/0x0404, config
 * 0x0c1a/0x0c45/0x0c52, Inquiry_Complete 0x01, Command_Status 0x0f,
 * Inquiry Results 0x02/0x22/0x2f), 0xfe3a translation vs local fallback,
 * and LE Meta Advertising Reports (0x3e/0x02 legacy, 0x3e/0x0d extended)
 * both received from WCN8841 and enqueued into rx_ring_queue for bluetoothd.
 */
#ifndef VENICE_BT_SCAN_LIVE_H
#define VENICE_BT_SCAN_LIVE_H

#include <stdbool.h>
#include <stdint.h>

#include "bt_hci.h"

#define VENICE_BT_SCAN_LIVE_INTERVAL_NS (5000ULL * 1000000ULL) /* >= 5 s between repeat lines */

enum bt_scan_live_kind {
	BT_SCAN_LIVE_NONE = 0,
	BT_SCAN_LIVE_INQ_RESULT,
	BT_SCAN_LIVE_LE_ADV,
	BT_SCAN_LIVE_LE_EXT_ADV,
};

struct bt_scan_live_stats {
	uint32_t inq_cmd;       /* 0x0401 / 0x0403 sent to controller */
	uint32_t inq_cancel;    /* 0x0402 / 0x0404 sent to controller */
	uint32_t inq_comp;      /* 0x01 Inquiry_Complete received */
	uint32_t inq_cmd_err;   /* 0x0f Command_Status != 0 for 0x0401/0x0403 */
	uint8_t  inq_comp_st;   /* last 0x01 Inquiry_Complete status byte */
	uint8_t  inq_last_st;   /* last 0x0f Command_Status byte for 0x0401/0x0403 */
	uint32_t wr_scan_en;    /* 0x0c1a Write_Scan_Enable sent to controller */
	uint32_t wr_inq_mode;   /* 0x0c45 Write_Inquiry_Mode sent to controller */
	uint32_t wr_eir;        /* 0x0c52 Write_Extended_Inquiry_Response sent to controller */
	uint32_t fe3a_xlated;   /* 0xfe3a translated to 0x2041+0x2042 / 0x2042 */
	uint32_t fe3a_local;    /* 0xfe3a fell through to local answer (unexpected) */
	uint32_t inq_rx;        /* 0x02 / 0x22 / 0x2f valid packets received */
	uint32_t inq_enq;       /* 0x02 / 0x22 / 0x2f enqueued toward bluetoothd */
	uint32_t inq_drop;      /* 0x02 / 0x22 / 0x2f dropped before enqueue */
	uint32_t adv_rx;        /* 0x3e/0x02 valid packets received */
	uint32_t adv_enq;       /* 0x3e/0x02 enqueued toward bluetoothd */
	uint32_t adv_drop;      /* 0x3e/0x02 dropped before enqueue */
	uint32_t ext_rx;        /* 0x3e/0x0d valid packets received */
	uint32_t ext_enq;       /* 0x3e/0x0d enqueued toward bluetoothd */
	uint32_t ext_drop;      /* 0x3e/0x0d dropped before enqueue */
	uint32_t adv_rpts;      /* sum of Num_Reports across valid 0x3e/0x02 & 0x3e/0x0d */
};

static inline enum bt_scan_live_kind
bt_scan_live_classify_rx(const uint8_t *ev, unsigned len)
{
	if (ev == NULL || len < 3u || ev[0] != BT_H4_EVENT || len != 3u + (unsigned)ev[2]) {
		return BT_SCAN_LIVE_NONE;
	}
	switch (ev[1]) {
	case 0x02:
	case 0x22:
	case 0x2f:
		return BT_SCAN_LIVE_INQ_RESULT;
	case 0x3e:
		if (len >= 4u) {
			if (ev[3] == 0x02u) {
				return BT_SCAN_LIVE_LE_ADV;
			}
			if (ev[3] == 0x0du) {
				return BT_SCAN_LIVE_LE_EXT_ADV;
			}
		}
		return BT_SCAN_LIVE_NONE;
	default:
		return BT_SCAN_LIVE_NONE;
	}
}

static inline void
bt_scan_live_track_tx(struct bt_scan_live_stats *st, const uint8_t *cmd, unsigned len)
{
	uint16_t op;

	if (st == NULL || cmd == NULL || len < 4u || cmd[0] != BT_H4_COMMAND || len != 4u + (unsigned)cmd[3]) {
		return;
	}
	op = bt_opcode(cmd, len);
	if ((op == 0x0401u && cmd[3] == 5u) || (op == 0x0403u && cmd[3] == 9u)) {
		st->inq_cmd++;
	} else if ((op == 0x0402u || op == 0x0404u) && cmd[3] == 0u) {
		st->inq_cancel++;
	} else if (op == 0x0c1au && cmd[3] == 1u) {
		st->wr_scan_en++;
	} else if (op == 0x0c45u && cmd[3] == 1u) {
		st->wr_inq_mode++;
	} else if (op == 0x0c52u && cmd[3] == 241u) {
		st->wr_eir++;
	}
}

static inline enum bt_scan_live_kind
bt_scan_live_track_rx(struct bt_scan_live_stats *st, const uint8_t *ev, unsigned len)
{
	enum bt_scan_live_kind kind = bt_scan_live_classify_rx(ev, len);

	if (st == NULL || ev == NULL || len < 3u || ev[0] != BT_H4_EVENT || len != 3u + (unsigned)ev[2]) {
		return BT_SCAN_LIVE_NONE;
	}
	if (ev[1] == 0x01u && len >= 4u) {
		st->inq_comp++;
		st->inq_comp_st = ev[3];
		return BT_SCAN_LIVE_NONE;
	}
	if (ev[1] == 0x0fu && len >= 7u) {
		uint16_t op = (uint16_t)(ev[5] | ((unsigned)ev[6] << 8));
		if (op == 0x0401u || op == 0x0403u) {
			st->inq_last_st = ev[3];
			if (ev[3] != 0x00u) {
				st->inq_cmd_err++;
			}
		}
		return BT_SCAN_LIVE_NONE;
	}
	if (kind == BT_SCAN_LIVE_NONE) {
		return BT_SCAN_LIVE_NONE;
	}
	switch (kind) {
	case BT_SCAN_LIVE_INQ_RESULT:
		st->inq_rx++;
		break;
	case BT_SCAN_LIVE_LE_ADV:
		st->adv_rx++;
		if (len >= 5u) {
			st->adv_rpts += (uint32_t)ev[4];
		}
		break;
	case BT_SCAN_LIVE_LE_EXT_ADV:
		st->ext_rx++;
		if (len >= 5u) {
			st->adv_rpts += (uint32_t)ev[4];
		}
		break;
	default:
		break;
	}
	return kind;
}

static inline void
bt_scan_live_track_enqueue(struct bt_scan_live_stats *st, enum bt_scan_live_kind kind, bool enqueued)
{
	if (st == NULL || kind == BT_SCAN_LIVE_NONE) {
		return;
	}
	switch (kind) {
	case BT_SCAN_LIVE_INQ_RESULT:
		if (enqueued) {
			st->inq_enq++;
		} else {
			st->inq_drop++;
		}
		break;
	case BT_SCAN_LIVE_LE_ADV:
		if (enqueued) {
			st->adv_enq++;
		} else {
			st->adv_drop++;
		}
		break;
	case BT_SCAN_LIVE_LE_EXT_ADV:
		if (enqueued) {
			st->ext_enq++;
		} else {
			st->ext_drop++;
		}
		break;
	default:
		break;
	}
}

static inline bool
bt_scan_live_eq(const struct bt_scan_live_stats *a, const struct bt_scan_live_stats *b)
{
	return a->inq_cmd == b->inq_cmd &&
	    a->inq_rx == b->inq_rx &&
	    a->inq_enq == b->inq_enq &&
	    a->inq_drop == b->inq_drop &&
	    a->adv_rx == b->adv_rx &&
	    a->adv_enq == b->adv_enq &&
	    a->adv_drop == b->adv_drop &&
	    a->ext_rx == b->ext_rx &&
	    a->ext_enq == b->ext_enq &&
	    a->ext_drop == b->ext_drop &&
	    a->adv_rpts == b->adv_rpts;
}

static inline bool
bt_scan_live_inq_eq(const struct bt_scan_live_stats *a, const struct bt_scan_live_stats *b)
{
	return a->inq_cmd == b->inq_cmd &&
	    a->inq_cancel == b->inq_cancel &&
	    a->inq_comp == b->inq_comp &&
	    a->inq_comp_st == b->inq_comp_st &&
	    a->inq_cmd_err == b->inq_cmd_err &&
	    a->inq_last_st == b->inq_last_st &&
	    a->wr_scan_en == b->wr_scan_en &&
	    a->wr_inq_mode == b->wr_inq_mode &&
	    a->wr_eir == b->wr_eir &&
	    a->fe3a_xlated == b->fe3a_xlated &&
	    a->fe3a_local == b->fe3a_local;
}

static inline bool
bt_scan_live_should_log(const struct bt_scan_live_stats *cur,
    const struct bt_scan_live_stats *last,
    uint64_t now_ns, uint64_t last_log_ns,
    uint32_t cur_defer, uint32_t last_defer,
    uint32_t cur_retry, uint32_t last_retry)
{
	bool changed;

	if (cur == NULL || last == NULL) {
		return false;
	}
	changed = !bt_scan_live_eq(cur, last) || !bt_scan_live_inq_eq(cur, last) ||
	    cur_defer != last_defer || cur_retry != last_retry;
	if (!changed) {
		return false;
	}
	if (last_log_ns == 0u) {
		return true;
	}
	if (now_ns < last_log_ns) {
		return false;
	}
	return (now_ns - last_log_ns) >= VENICE_BT_SCAN_LIVE_INTERVAL_NS;
}

#endif /* VENICE_BT_SCAN_LIVE_H */
