/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2, normal non-MLO STA only. Transport metadata and completion matching.
 * No access to payloads, logs, key derivation, or authorization state. */
#ifndef VENICE_FIG_INSTALL_H
#define VENICE_FIG_INSTALL_H
#include "venice_fig_p201.h"
#include "venice_fig_p212.h"

#define VENICE_INSTALL_WIRE_PAIRWISE 0u
#define VENICE_INSTALL_WIRE_GROUP    1u
#define VENICE_INSTALL_COMPLETE_ID   0x5003u
#define VENICE_INSTALL_COMPLETE_TLV  0x002a0018u
#define VENICE_INSTALL_CMD_BYTES     136u

enum venice_install_result {
	VENICE_INSTALL_OTHER = 0,    /* unrelated, stale, wrong peer or not armed */
	VENICE_INSTALL_OK = 1,       /* exact match and firmware status zero */
	VENICE_INSTALL_REJECT = 2,   /* exact match and firmware status nonzero */
	VENICE_INSTALL_INVALID = 3   /* malformed completion or unexpected metadata */
};

static inline bool
venice_install_role(bool pairwise, uint32_t index)
{
	return pairwise ? index == 0u : (index >= 1u && index <= 3u);
}

static inline uint32_t
venice_install_flags(bool pairwise)
{
	return pairwise ? VENICE_INSTALL_WIRE_PAIRWISE : VENICE_INSTALL_WIRE_GROUP;
}

/* Only once, immediately after the v236 p201 packer, before send. Caller
 * retains original checks and MUST wipe the staging buffer on any exit.
 * This intentionally rejects already converted commands and extra flags. */
static inline bool
venice_install_fix_p201(uint8_t *htc, size_t len, uint8_t ep, uint32_t vdev,
    const uint8_t *peer, bool pairwise, uint32_t index)
{
	if (!htc || len != VENICE_INSTALL_CMD_BYTES || ep == 0u || ep >= 9u ||
	    htc[0] != ep || vdev >= 6u || !venice_install_role(pairwise, index) ||
	    venice_p201_r16_le(htc + 2u) != len - 8u ||
	    venice_p201_r32_le(htc + 8u) != VENICE_P201_WMI_CMD_VDEV_INSTALL_KEY) {
		return false;
	}
	uint8_t *fp = htc + 12u;
	uint32_t sw = pairwise ? VENICE_P201_WMI_KEY_FLAG_PAIRWISE :
	    VENICE_P201_WMI_KEY_FLAG_GROUP;
	if (venice_p201_r32_le(fp) != 0x00600064u ||
	    !v212_match(true, vdev, peer, venice_p201_r32_le(fp + 4u), fp + 8u) ||
	    venice_p201_r32_le(fp + 0x10u) != index ||
	    venice_p201_r32_le(fp + 0x14u) != sw ||
	    venice_p201_r32_le(fp + 0x18u) != VENICE_P201_WMI_CIPHER_AES_CCM ||
	    venice_p201_r32_le(fp + 0x54u) != VENICE_P201_CCMP128_KEY_LEN ||
	    venice_p201_r32_le(fp + 0x58u) != 0u ||
	    venice_p201_r32_le(fp + 0x5cu) != 0u ||
	    venice_p201_r32_le(fp + 0x60u) != (pairwise ? 0u : 1u) ||
	    venice_p201_r32_le(fp + 0x64u) != index ||
	    venice_p201_r32_le(fp + 0x68u) != 0x00110010u) return false;
	venice_p201_w32_le(fp + 0x14u, venice_install_flags(pairwise));
	/* Normal STA doesn't use the extra group-key-id override. The ordinary
	 * key index stays at +0x10; counters and array bytes remain untouched. */
	venice_p201_w32_le(fp + 0x60u, 0u);
	venice_p201_w32_le(fp + 0x64u, 0u);
	return true;
}

/* wmi includes the four-byte event ID. len excludes both HTC and trailer.
 * status is written only for a matching, well-formed event. The caller
 * supplies a pending transaction for the current connection under its lock. */
static inline enum venice_install_result
venice_install_ack_wmi(const uint8_t *wmi, size_t len, bool pending,
    uint32_t vdev, const uint8_t *peer, bool pairwise, uint32_t index,
    uint32_t *status)
{
	if (!pending || !wmi || len < 4u ||
	    venice_p201_r32_le(wmi) != VENICE_INSTALL_COMPLETE_ID)
		return VENICE_INSTALL_OTHER;
	if (len != 32u || venice_p201_r32_le(wmi + 4u) != VENICE_INSTALL_COMPLETE_TLV ||
	    vdev >= 6u || !venice_install_role(pairwise, index)) return VENICE_INSTALL_INVALID;
	const uint8_t *fp = wmi + 4u;
	if (!v212_match(true, vdev, peer, venice_p201_r32_le(fp + 4u), fp + 8u) ||
	    venice_p201_r32_le(fp + 0x10u) != index) return VENICE_INSTALL_OTHER;
	if (venice_p201_r32_le(fp + 0x14u) != venice_install_flags(pairwise))
		return VENICE_INSTALL_INVALID;
	uint32_t rc = venice_p201_r32_le(fp + 0x18u);
	if (status) *status = rc;
	return rc == 0u ? VENICE_INSTALL_OK : VENICE_INSTALL_REJECT;
}

static inline enum venice_install_result
venice_install_ack_htc(const uint8_t *frame, size_t received, size_t capacity,
    uint8_t ep, bool pending, uint32_t vdev, const uint8_t *peer,
    bool pairwise, uint32_t index, uint32_t *status)
{
	if (!pending || !frame || !ep || ep >= 9u || received > capacity ||
	    received < 12u || frame[0] != ep) return VENICE_INSTALL_OTHER;
	size_t plen = venice_p201_r16_le(frame + 2u);
	bool trailer = (frame[1] & 2u) != 0u;
	size_t tail = trailer ? frame[4] : 0u;
	if (plen < tail + 4u || venice_p201_r32_le(frame + 8u) != VENICE_INSTALL_COMPLETE_ID)
		return VENICE_INSTALL_OTHER;
	if (plen != received - 8u || plen - tail != 32u || (trailer && tail < 4u))
		return VENICE_INSTALL_INVALID;
	/* Validate trailer boundaries. Credit consumption stays with CE2. */
	size_t off = 8u + plen - tail;
	while (off < received) {
		if (received - off < 4u) return VENICE_INSTALL_INVALID;
		size_t n = frame[off + 1u];
		if (n > received - off - 4u || (frame[off] == 1u && (n & 3u)))
			return VENICE_INSTALL_INVALID;
		off += 4u + n;
	}
	return venice_install_ack_wmi(frame + 8u, plen - tail, pending,
	    vdev, peer, pairwise, index, status);
}
#endif
