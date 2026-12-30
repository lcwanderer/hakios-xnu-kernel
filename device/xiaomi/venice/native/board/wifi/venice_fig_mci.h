/* SPDX-License-Identifier: APSL-2.0 */
/* Bounded, read-only summary of WCN8841 Data20.msc (0x100784cb) messages.
 * These are FWLOG record counts, not unique transactions. A WLAN version
 * query can carry version zero. It does not establish BT handshake failure.
 * Never capture GPM bodies, addresses, or raw BT packets. */
#ifndef VENICE_FIG_MCI_H
#define VENICE_FIG_MCI_H

#include "venice_fig_p184.h"

struct venice_fig_mci {
	uint32_t frames, skipped, records, malformed;
	uint32_t update, pending, ack, query, wlan_resp, disable;
	uint32_t rx_records, rx_typed, rx_type, rx_subtype;
	uint32_t managers, last_bt_state, timeout, not_init, cal_fail, no_cb;
	struct venice_p184 *p184;
	bool p184_tail;
};

static inline struct venice_fig_mci *
venice_fig_mci_frame(struct venice_fig_mci *m, const uint8_t *wmi,
    uint32_t pay_end, uint16_t wmi_len)
{
	if (m == NULL) return NULL;
	/* The outer DIAG header is inspected before matching catalog numbers.
	 * Require an intact v2 frame. Legacy layouts are deliberately excluded. */
	if (pay_end < 64u || pay_end != wmi_len ||
	    venice_wmi_r16(wmi + 4u) != pay_end - 8u ||
	    venice_wmi_r32(wmi + 16u) != 4u ||
	    venice_wmi_r32(wmi + 20u) != 0x100784cbu ||
	    venice_wmi_r32(wmi + 52u) != VENICE_FWLOG_V2_REC_MAGIC) {
		m->skipped++;
		return NULL;
	}
	m->frames++;
	return m;
}

/* The caller has checked the full record against the TLV bounds. */
static inline void
venice_fig_mci_record(struct venice_fig_mci *m, uint16_t id,
    const uint8_t *args, uint8_t len)
{
	m->records++;
	switch (id) {
	case 0x0954u:
		if (len != 12u) break;
		m->update++;
		m->pending = venice_wmi_r32(args);
		m->ack = venice_wmi_r32(args + 8u);
		return;
	case 0x0958u:
		if (len != 28u) break;
		m->query++;
		return;
	case 0x0959u:
		if (len != 20u) break;
		m->wlan_resp++;
		return;
	case 0x095du:
		if (len != 12u) break;
		m->disable++;
		return;
	case 0x4148u: case 0x4149u: case 0x414au: case 0x414bu:
	case 0x414cu: case 0x414du: case 0x414eu: case 0x414fu: {
		static const uint8_t rx_len[] = { 32, 20, 32, 28, 16, 20, 20, 24 };
		if (len != rx_len[id - 0x4148u]) break;
		m->rx_records++;
		if (id == 0x414cu) {
			m->rx_typed++;
			m->rx_type = venice_wmi_r32(args);
			m->rx_subtype = venice_wmi_r32(args + 4u);
		}
		return;
	}
	case 0x417au:
		if (len != 32u) break;
		m->managers++;
		m->last_bt_state = venice_wmi_r32(args + 16u);
		return;
	case 0x08e3u:
		if (len != 12u) break;
		if (venice_wmi_r32(args)) m->timeout++;
		return;
	case 0x0905u: case 0x400bu:
		if (len != 4u) break;
		m->not_init++;
		return;
	case 0x4147u:
		if (len != 4u) break;
		m->cal_fail++;
		return;
	case 0x8379u:
		if (len != 0u) break;
		m->no_cb++;
		return;
	default:
		return;
	}
	m->malformed++;
}
#endif
