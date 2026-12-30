/* SPDX-License-Identifier: APSL-2.0 */
/* Optional WCN8841 compatibility probe, selected by adding 0x100 to bt_quirks.
 * R633 requests the Broadcom-specific controller cache immediately before
 * bluetoothd reconnects. WCN8841 has no corresponding cache in this driver. */
#ifndef VENICE_BT_CACHE_H
#define VENICE_BT_CACHE_H

#include "bt_hci.h"

#define BT_Q_NO_BCM_CACHE 0x100u
#define BT_Q_NO_BCM_BATCH 0x200u

static inline unsigned
venice_bt_local_answer(const uint8_t *command, unsigned length,
    uint32_t quirks, uint8_t *event, unsigned room)
{
	uint16_t op = bt_opcode(command, length);
	bool cache = (quirks & BT_Q_NO_BCM_CACHE) && length == 5 &&
	    op == 0xfd23 && command[3] == 1 && command[4] == 0x0a;
	/* The R644 client waited after 0xfce9/0x10. The transport has no
	 * Broadcom batched matching-rule, address-list or PCF scan offload.
	 * Do not claim these asynchronous requests have been queued. */
	bool batch = (quirks & BT_Q_NO_BCM_BATCH) && op == 0xfce9 && length >= 5 &&
	    length == 4u + command[3] && command[4] >= 0x10 && command[4] <= 0x12;
	if (cache || batch) {
		/* Command Complete, one credit, Unknown HCI Command. No dummy data. */
		const uint8_t unsupported[] = { BT_H4_EVENT, 0x0e, 4, 1, command[1], command[2], 0x01 };
		if (room < sizeof(unsupported)) {
			return 0;
		}
		memcpy(event, unsupported, sizeof(unsupported));
		return sizeof(unsupported);
	}
	return bt_answer_here(command, length, quirks, event, room);
}
#endif
