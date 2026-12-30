/* SPDX-License-Identifier: APSL-2.0 */
/* qca_cld3_fig_v2.ko __wmi_control_rx+0x44 takes the low 24 bits.
 * RX event table index 14 is 0x7001. TX peer create still uses 0x6001.
 * Do not reinterpret any high byte as an authorization to dispatch. */
#ifndef VENICE_FIG_RXID_H
#define VENICE_FIG_RXID_H
#define VENICE_RX_ID_MASK 0x00ffffffu
#define VENICE_RX_MGMT_FP_TAG 0x2cu
#define VENICE_RX_MGMT_FP_LEN 0x44u
static inline uint32_t
venice_rx_event_id(uint32_t word)
{
	return word & VENICE_RX_ID_MASK;
}

enum venice_rx_shape { VENICE_RX_BAD, VENICE_RX_TAG, VENICE_RX_VALID };
/* evt_attr_list, entry 0x7001: 0x3fc4802c, 0x7fc01011. The first
 * size includes the TLV header. The second is a variable byte array.
 * Do not use the array length as an alternative frame length. */
static inline enum venice_rx_shape
venice_rx_mgmt_shape(const uint8_t *w, uint16_t n)
{
	if (!w || n < 8u) return VENICE_RX_BAD;
	uint32_t word = venice_wmi_r32(w);
	if (venice_rx_event_id(word) != VENICE_WMI_EVT_MGMT_RX || (word >> 24) ||
	    venice_wmi_r16(w + 6u) != VENICE_RX_MGMT_FP_TAG) return VENICE_RX_TAG;
	const uint32_t pos = 8u + VENICE_RX_MGMT_FP_LEN;
	if (venice_wmi_r16(w + 4u) != VENICE_RX_MGMT_FP_LEN || n < pos + 4u)
		return VENICE_RX_BAD;
	if (venice_wmi_r16(w + pos + 2u) != VENICE_WMI_TLV_ARRAY_BYTE) return VENICE_RX_TAG;
	const uint32_t bytes = venice_wmi_r16(w + pos), frame_len = venice_wmi_r32(w + 24u);
	if (bytes > (uint32_t)n - pos - 4u || frame_len < 24u || frame_len > bytes ||
	    bytes - frame_len > 3u) return VENICE_RX_BAD;
	const uint8_t *frame = w + pos + 4u;
	if ((frame[0] & 0xfu) != 0u) return VENICE_RX_BAD;
	if (frame[0] == 0x80u || frame[0] == 0x50u) {
		if (frame_len < 36u) return VENICE_RX_BAD;
		for (uint32_t i = 36u; i < frame_len; ) {
			if (frame_len - i < 2u || frame[i + 1u] > frame_len - i - 2u) return VENICE_RX_BAD;
			i += 2u + frame[i + 1u];
		}
	}
	return VENICE_RX_VALID;
}

struct venice_ce2_class {
	uint32_t total, small, bad, empty, trailer, ctrl, other, wmi;
	uint32_t high, old, mgmt, tagged, rejected, valid, beacon, probe, ctrl_other, diag, chan, scan;
};
/* Consume no buffers, alter no messages. Exactly one primary bucket per
 * nonzero CE2 completion, including credit-only shutdown polling. */
static bool __attribute__((noinline, unused))
venice_ce2_observe(struct venice_ce2_class *c, const uint8_t *f, uint16_t n,
    uint16_t cap, uint8_t wmi_ep)
{
	if (!n) return false;
	c->total++;
	if (!f || n < 8u || cap < 8u) { c->small++; return false; }
	uint16_t plen = venice_wmi_r16(f + 2u);
	bool has_trailer = (f[1] & VENICE_HTC_FLAG_RECV_TRAILER) != 0u;
	uint8_t tr = has_trailer ? f[4] : 0;
	if (n > cap || plen > n - 8u || tr > plen || (has_trailer && tr < 4u)) {
		c->bad++; return false;
	}
	uint16_t len = (uint16_t)(plen - tr);
	if (!len) {
		if (tr) c->trailer++; else c->empty++;
		return false;
	}
	if (!f[0]) {
		c->ctrl++;
		if (len < 2u || (venice_wmi_r16(f+8u) != 1u && venice_wmi_r16(f+8u) != 3u &&
		    venice_wmi_r16(f+8u) != 6u))
			c->ctrl_other++;
		return false;
	}
	if (f[0] != wmi_ep || !wmi_ep) { c->other++; return false; }
	if (len < 4u) { c->small++; return false; }
	c->wmi++;
	const uint8_t *w = f + 8u;
	uint32_t word = venice_wmi_r32(w), eid = venice_rx_event_id(word);
	if (word >> 24) c->high++;
	if (eid == 0x6001u) c->old++;
	if (word == VENICE_WMI_EVT_DIAG_EVENT) c->diag++;
	if (word == VENICE_WMI_EVT_CHAN_INFO) c->chan++;
	if (word == VENICE_WMI_EVT_SCAN) c->scan++;
	if (eid != VENICE_WMI_EVT_MGMT_RX) return false;
	c->mgmt++;
	enum venice_rx_shape shape = venice_rx_mgmt_shape(w,len);
	if (shape == VENICE_RX_BAD) { c->rejected++; return false; }
	if (shape == VENICE_RX_TAG) { c->tagged++; return false; }
	c->valid++;
	uint8_t type = w[8u + VENICE_RX_MGMT_FP_LEN + 4u];
	if (type == 0x80u) c->beacon++;
	if (type == 0x50u) c->probe++;
	return true;
}
#endif
