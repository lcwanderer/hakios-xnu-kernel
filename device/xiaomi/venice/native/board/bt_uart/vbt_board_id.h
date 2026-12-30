/* SPDX-License-Identifier: APSL-2.0 */
/* Only the WCN8841 unified Command Complete shape. No filename selection.
 * The regular firmware worker is the sole reader until it publishes CBC. */
#ifndef VENICE_BT_BOARD_ID_H
#define VENICE_BT_BOARD_ID_H

static inline bool
vbt_board_mid(const uint8_t *rx, unsigned len, uint32_t clen)
{
	static const uint8_t expected[] = { 4,14,18,1,0,252,0,0x19,12,
	    0x24,0,0,0, 0x18,0x9d,0,2,0,2,0x2b,0x40 };
	return rx && len == sizeof(expected) && clen == len &&
	    !memcmp(rx, expected, sizeof(expected));
}

static inline bool
vbt_board_reply(const uint8_t *rx, unsigned len, uint32_t clen, uint16_t *code)
{
	static const uint8_t header[] = { 4,14,8,1,0,252,0,0x23,2 };
	if (!rx || !code || len != 11u || clen != len ||
	    memcmp(rx, header, sizeof(header))) return false;
	*code = (uint16_t)(((uint16_t)rx[9] << 8) | rx[10]);
	return true;
}
#endif
