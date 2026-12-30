/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Classic BR/EDR & BLE discovery, connection, and pairing HCI completeness audit
 * for bt_host_v3 (iOS 27.3 / 24C69 D93AP, WCN8841 BTSPI).
 *
 * Pure: no hardware, no locks, host-testable under -O2 and ASan/UBSan.
 *
 * Guarantees verified by unit tests:
 *   - Classic Inquiry (0x0401/0x0402/0x0403/0x0404), Remote Name Request (0x0419/0x041a),
 *     Create Connection (0x0405/0x0408/0x0409/0x040a/0x0406), Classic SSP/SC/LinkKey/PIN
 *     pairing, and BLE Connection/SMP pairing commands are NEVER swallowed or rewritten
 *     by bt_answer_here(), venice_bt_local_answer(), bt_translate(), or
 *     bt_translate_atomic_scan().
 *   - All standard Classic/BLE discovery, connection, and pairing events and valid ACL
 *     connection handles (0x0000..0x0eff) pass straight through bt_rewrite() intact.
 *   - Tracks compact diagnostic counters for live verification logs.
 */
#ifndef BOARD_BT_CLASSIC_LE_H
#define BOARD_BT_CLASSIC_LE_H

#include <stdbool.h>
#include <stdint.h>

#include "bt_hci.h"
#include "bt_cache.h"

enum bt_cle_class {
	BT_CLE_NONE = 0,
	BT_CLE_CLASSIC_INQUIRY,
	BT_CLE_CLASSIC_RNR,
	BT_CLE_CLASSIC_CONN,
	BT_CLE_CLASSIC_PAIR,
	BT_CLE_CLASSIC_CONFIG,
	BT_CLE_LE_CONN,
	BT_CLE_LE_PAIR,
};

struct bt_cle_cmd_spec {
	uint16_t          opcode;
	uint8_t           min_plen;
	uint8_t           max_plen;
	enum bt_cle_class kind;
	const char       *name;
};

static const struct bt_cle_cmd_spec bt_cle_cmds[] = {
	/* Classic BR/EDR Inquiry & Remote Name Request */
	{ 0x0401,  5,  5, BT_CLE_CLASSIC_INQUIRY, "HCI_Inquiry" },
	{ 0x0402,  0,  0, BT_CLE_CLASSIC_INQUIRY, "HCI_Inquiry_Cancel" },
	{ 0x0403,  9,  9, BT_CLE_CLASSIC_INQUIRY, "HCI_Periodic_Inquiry_Mode" },
	{ 0x0404,  0,  0, BT_CLE_CLASSIC_INQUIRY, "HCI_Exit_Periodic_Inquiry_Mode" },
	{ 0x0419, 10, 10, BT_CLE_CLASSIC_RNR,     "HCI_Remote_Name_Request" },
	{ 0x041a,  6,  6, BT_CLE_CLASSIC_RNR,     "HCI_Remote_Name_Request_Cancel" },

	/* Classic BR/EDR Connection & Remote Info */
	{ 0x0405, 13, 13, BT_CLE_CLASSIC_CONN,    "HCI_Create_Connection" },
	{ 0x0406,  3,  3, BT_CLE_CLASSIC_CONN,    "HCI_Disconnect" },
	{ 0x0408,  6,  6, BT_CLE_CLASSIC_CONN,    "HCI_Create_Connection_Cancel" },
	{ 0x0409,  7,  7, BT_CLE_CLASSIC_CONN,    "HCI_Accept_Connection_Request" },
	{ 0x040a,  7,  7, BT_CLE_CLASSIC_CONN,    "HCI_Reject_Connection_Request" },
	{ 0x041b,  2,  2, BT_CLE_CLASSIC_CONN,    "HCI_Read_Remote_Supported_Features" },
	{ 0x041c,  3,  3, BT_CLE_CLASSIC_CONN,    "HCI_Read_Remote_Extended_Features" },
	{ 0x041d,  2,  2, BT_CLE_CLASSIC_CONN,    "HCI_Read_Remote_Version_Information" },

	/* Classic BR/EDR Pairing (Link Key, PIN, SSP, SC OOB) */
	{ 0x040b, 22, 22, BT_CLE_CLASSIC_PAIR,    "HCI_Link_Key_Request_Reply" },
	{ 0x040c,  6,  6, BT_CLE_CLASSIC_PAIR,    "HCI_Link_Key_Request_Negative_Reply" },
	{ 0x040d, 23, 23, BT_CLE_CLASSIC_PAIR,    "HCI_PIN_Code_Request_Reply" },
	{ 0x040e,  6,  6, BT_CLE_CLASSIC_PAIR,    "HCI_PIN_Code_Request_Negative_Reply" },
	{ 0x0411,  2,  2, BT_CLE_CLASSIC_PAIR,    "HCI_Authentication_Requested" },
	{ 0x0413,  3,  3, BT_CLE_CLASSIC_PAIR,    "HCI_Set_Connection_Encryption" },
	{ 0x042b,  9,  9, BT_CLE_CLASSIC_PAIR,    "HCI_IO_Capability_Request_Reply" },
	{ 0x042c,  6,  6, BT_CLE_CLASSIC_PAIR,    "HCI_User_Confirmation_Request_Reply" },
	{ 0x042d,  6,  6, BT_CLE_CLASSIC_PAIR,    "HCI_User_Confirmation_Request_Negative_Reply" },
	{ 0x042e, 10, 10, BT_CLE_CLASSIC_PAIR,    "HCI_User_Passkey_Request_Reply" },
	{ 0x042f,  6,  6, BT_CLE_CLASSIC_PAIR,    "HCI_User_Passkey_Request_Negative_Reply" },
	{ 0x0430, 38, 38, BT_CLE_CLASSIC_PAIR,    "HCI_Remote_OOB_Data_Request_Reply" },
	{ 0x0433,  6,  6, BT_CLE_CLASSIC_PAIR,    "HCI_Remote_OOB_Data_Request_Negative_Reply" },
	{ 0x0434,  7,  7, BT_CLE_CLASSIC_PAIR,    "HCI_IO_Capability_Request_Negative_Reply" },
	{ 0x0445, 70, 70, BT_CLE_CLASSIC_PAIR,    "HCI_Remote_OOB_Extended_Data_Request_Reply" },

	/* Classic BR/EDR HFP / Synchronous Connection (SCO/eSCO) */
	{ 0x0428, 17, 17, BT_CLE_CLASSIC_CONN,    "HCI_Setup_Synchronous_Connection" },
	{ 0x0429, 21, 21, BT_CLE_CLASSIC_CONN,    "HCI_Accept_Synchronous_Connection_Request" },
	{ 0x042a,  7,  7, BT_CLE_CLASSIC_CONN,    "HCI_Reject_Synchronous_Connection_Request" },
	{ 0x043d, 59, 59, BT_CLE_CLASSIC_CONN,    "HCI_Enhanced_Setup_Synchronous_Connection" },
	{ 0x043e, 63, 63, BT_CLE_CLASSIC_CONN,    "HCI_Enhanced_Accept_Synchronous_Connection_Request" },

	/* Classic Host Config for Discovery & SSP/SC */
	{ 0x0c13, 248, 248, BT_CLE_CLASSIC_CONFIG, "HCI_Write_Local_Name" },
	{ 0x0c14,   0,   0, BT_CLE_CLASSIC_CONFIG, "HCI_Read_Local_Name" },
	{ 0x0c19,   0,   0, BT_CLE_CLASSIC_CONFIG, "HCI_Read_Scan_Enable" },
	{ 0x0c1a,   1,   1, BT_CLE_CLASSIC_CONFIG, "HCI_Write_Scan_Enable" },
	{ 0x0c23,   0,   0, BT_CLE_CLASSIC_CONFIG, "HCI_Read_Class_of_Device" },
	{ 0x0c24,   3,   3, BT_CLE_CLASSIC_CONFIG, "HCI_Write_Class_of_Device" },
	{ 0x0c44,   0,   0, BT_CLE_CLASSIC_CONFIG, "HCI_Read_Inquiry_Mode" },
	{ 0x0c45,   1,   1, BT_CLE_CLASSIC_CONFIG, "HCI_Write_Inquiry_Mode" },
	{ 0x0c51,   0,   0, BT_CLE_CLASSIC_CONFIG, "HCI_Read_Extended_Inquiry_Response" },
	{ 0x0c52, 241, 241, BT_CLE_CLASSIC_CONFIG, "HCI_Write_Extended_Inquiry_Response" },
	{ 0x0c55,   0,   0, BT_CLE_CLASSIC_CONFIG, "HCI_Read_Simple_Pairing_Mode" },
	{ 0x0c56,   1,   1, BT_CLE_CLASSIC_CONFIG, "HCI_Write_Simple_Pairing_Mode" },
	{ 0x0c6c,   0,   0, BT_CLE_CLASSIC_CONFIG, "HCI_Read_LE_Host_Support" },
	{ 0x0c6d,   2,   2, BT_CLE_CLASSIC_CONFIG, "HCI_Write_LE_Host_Support" },
	{ 0x0c79,   0,   0, BT_CLE_CLASSIC_CONFIG, "HCI_Read_Secure_Connections_Host_Support" },
	{ 0x0c7a,   1,   1, BT_CLE_CLASSIC_CONFIG, "HCI_Write_Secure_Connections_Host_Support" },

	/* BLE Connection & SMP/SC Pairing */
	{ 0x200d, 25, 25, BT_CLE_LE_CONN,         "LE_Create_Connection" },
	{ 0x200e,  0,  0, BT_CLE_LE_CONN,         "LE_Create_Connection_Cancel" },
	{ 0x2013, 14, 14, BT_CLE_LE_CONN,         "LE_Connection_Update" },
	{ 0x2016,  2,  2, BT_CLE_LE_CONN,         "LE_Read_Remote_Features" },
	{ 0x2019, 28, 28, BT_CLE_LE_PAIR,         "LE_Enable_Encryption" },
	{ 0x201a, 18, 18, BT_CLE_LE_PAIR,         "LE_Long_Term_Key_Request_Reply" },
	{ 0x201b,  2,  2, BT_CLE_LE_PAIR,         "LE_Long_Term_Key_Request_Negative_Reply" },
	{ 0x2020, 14, 14, BT_CLE_LE_CONN,         "LE_Remote_Connection_Parameter_Request_Reply" },
	{ 0x2021,  3,  3, BT_CLE_LE_CONN,         "LE_Remote_Connection_Parameter_Request_Negative_Reply" },
	{ 0x2025,  0,  0, BT_CLE_LE_PAIR,         "LE_Read_Local_P256_Public_Key" },
	{ 0x2026, 64, 64, BT_CLE_LE_PAIR,         "LE_Generate_DHKey" },
	{ 0x2043, 10, 58, BT_CLE_LE_CONN,         "LE_Extended_Create_Connection" },
	{ 0x205e, 65, 65, BT_CLE_LE_PAIR,         "LE_Generate_DHKey_v2" },
};

struct bt_cle_stats {
	uint32_t inq_start;
	uint32_t inq_cancel;
	uint32_t inq_results;
	uint32_t inq_complete;
	uint32_t rnr_req;
	uint32_t rnr_complete;
	uint32_t classic_cc;
	uint32_t le_cc;
	uint32_t classic_pair;
	uint32_t le_pair;
	uint32_t malformed;
	uint16_t last_mal_op;
	uint16_t last_mal_len;
	uint8_t  last_mal_plen;
	uint8_t  last_mal_is_rx;
};

static inline const struct bt_cle_cmd_spec *
bt_cle_find_cmd(uint16_t opcode)
{
	for (size_t i = 0; i < sizeof(bt_cle_cmds) / sizeof(bt_cle_cmds[0]); i++) {
		if (bt_cle_cmds[i].opcode == opcode) {
			return &bt_cle_cmds[i];
		}
	}
	return NULL;
}

static inline bool
bt_cle_cmd_len_valid(const struct bt_cle_cmd_spec *spec, const uint8_t *cmd, unsigned len)
{
	if (spec == NULL || cmd == NULL || len < 4u || cmd[0] != BT_H4_COMMAND) {
		return false;
	}
	if (len != 4u + (unsigned)cmd[3]) {
		return false;
	}
	return cmd[3] >= spec->min_plen && cmd[3] <= spec->max_plen;
}

/*
 * Completeness check: confirms a standard Classic/BLE command is NEVER swallowed or
 * rewritten by bt_host's vendor/scan translators under QUIRKS.
 */
static inline bool
bt_cle_verify_passthrough(const uint8_t *cmd, unsigned len, uint32_t quirks)
{
	uint8_t ev[300];
	uint8_t tr[300];
	struct bt_atomic_scan scan;
	uint16_t asked = 0;

	if (bt_cle_find_cmd(bt_opcode(cmd, len)) == NULL) {
		return false;
	}
	if (venice_bt_local_answer(cmd, len, quirks, ev, sizeof(ev)) != 0u) {
		return false;
	}
	if (bt_translate(cmd, len, quirks, tr, sizeof(tr), &asked) != 0u) {
		return false;
	}
	if (bt_translate_atomic_scan(cmd, len, quirks, &scan)) {
		return false;
	}
	return true;
}

static inline void
bt_cle_track_tx(struct bt_cle_stats *st, const uint8_t *cmd, unsigned len)
{
	uint16_t op = bt_opcode(cmd, len);
	const struct bt_cle_cmd_spec *spec = bt_cle_find_cmd(op);

	if (st == NULL || spec == NULL) {
		return;
	}
	if (!bt_cle_cmd_len_valid(spec, cmd, len)) {
		st->malformed++;
		st->last_mal_op = op;
		st->last_mal_len = (uint16_t)(len > 0xffffu ? 0xffffu : len);
		st->last_mal_plen = len >= 4u ? cmd[3] : 0u;
		st->last_mal_is_rx = 0u;
		return;
	}
	switch (op) {
	case 0x0401: case 0x0403: st->inq_start++; break;
	case 0x0402: case 0x0404: st->inq_cancel++; break;
	case 0x0419: st->rnr_req++; break;
	case 0x0405: st->classic_cc++; break;
	case 0x200d: case 0x2043: st->le_cc++; break;
	default:
		if (spec->kind == BT_CLE_CLASSIC_PAIR) {
			st->classic_pair++;
		} else if (spec->kind == BT_CLE_LE_PAIR) {
			st->le_pair++;
		}
		break;
	}
}

static inline void
bt_cle_track_rx(struct bt_cle_stats *st, const uint8_t *ev, unsigned len)
{
	if (st == NULL || ev == NULL || len < 3u || ev[0] != BT_H4_EVENT) {
		return;
	}
	if (len != 3u + (unsigned)ev[2]) {
		uint16_t op = (uint16_t)ev[1];

		if (ev[1] == 0x0e && len >= 6u) {
			op = (uint16_t)(ev[4] | ((unsigned)ev[5] << 8));
		} else if (ev[1] == 0x0f && len >= 7u) {
			op = (uint16_t)(ev[5] | ((unsigned)ev[6] << 8));
		}
		st->malformed++;
		st->last_mal_op = op;
		st->last_mal_len = (uint16_t)(len > 0xffffu ? 0xffffu : len);
		st->last_mal_plen = ev[2];
		st->last_mal_is_rx = 1u;
		return;
	}
	switch (ev[1]) {
	case 0x01: st->inq_complete++; break;
	case 0x02: case 0x22: case 0x2f: st->inq_results++; break;
	case 0x07: st->rnr_complete++; break;
	case 0x16: case 0x17: case 0x18: case 0x31: case 0x32:
	case 0x33: case 0x34: case 0x36: case 0x3b:
		st->classic_pair++;
		break;
	case 0x3e:
		if (len >= 4u) {
			switch (ev[3]) {
			case 0x05: case 0x08: case 0x09:
				st->le_pair++;
				break;
			default:
				break;
			}
		}
		break;
	default:
		break;
	}
}

/* True if two stats snapshots are identical (avoids calling memcmp in kernel). */
static inline bool
bt_cle_stats_eq(const struct bt_cle_stats *a, const struct bt_cle_stats *b)
{
	return a->inq_start == b->inq_start &&
	    a->inq_cancel == b->inq_cancel &&
	    a->inq_results == b->inq_results &&
	    a->inq_complete == b->inq_complete &&
	    a->rnr_req == b->rnr_req &&
	    a->rnr_complete == b->rnr_complete &&
	    a->classic_cc == b->classic_cc &&
	    a->le_cc == b->le_cc &&
	    a->classic_pair == b->classic_pair &&
	    a->le_pair == b->le_pair &&
	    a->malformed == b->malformed &&
	    a->last_mal_op == b->last_mal_op &&
	    a->last_mal_len == b->last_mal_len &&
	    a->last_mal_plen == b->last_mal_plen &&
	    a->last_mal_is_rx == b->last_mal_is_rx;
}

/* True if the Classic/BLE ACL connection handle (12-bit, <= 0x0eff) is not the QCA debug handle. */
static inline bool
bt_cle_acl_handle_valid(uint16_t handle)
{
	return handle <= 0x0effu && handle != 0x2edcu;
}

#endif /* BOARD_BT_CLASSIC_LE_H */
