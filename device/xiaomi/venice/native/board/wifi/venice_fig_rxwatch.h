/* SPDX-License-Identifier: APSL-2.0 */
/* Receive diagnostics for the exact Data20.msc 0x100784cb stream.
 * Only called from the existing, bounded FWLOG v2 decoder. No ring
 * reconfiguration, packet storage, payload logging or additional requests. */
#ifndef VENICE_FIG_RXWATCH_H
#define VENICE_FIG_RXWATCH_H

#define VENICE_WMI_P146_RXWATCH (1u << 21)

struct venice_rxwatch_mac {
	uint32_t suspend, resume, last, suspend_nonzero;
	uint32_t cca_samples, rx_time_max, filt_samples, filter;
};
struct venice_rxwatch_phy {
	uint32_t chain_samples, listen_samples, chain, listen, zero_chain, zero_listen;
};
struct venice_rxwatch {
	struct venice_rxwatch_mac mac[2];
	struct venice_rxwatch_phy phy[2];
	uint32_t records, seen, bad_len, other, start, engine, next, chan, mgmt;
	uint32_t event_high, mgmt_high, old_event;
	uint32_t bcn_checks, bcn_found, bcn_rx, bcn_err, bcn_counter, bcn_max, probe_max;
	uint32_t deaf_set, deaf_clear, suspend_fail, stuck, dma_err, src, dst;
	uint32_t lna, off, bypass, ani_seen, ani_enabled, ani_bypass;
	uint32_t filter_set, filter, mask_verify, mask_fail;
};

/* IDs and exact argc are cross-checked against the on-disk vendor catalog.
 * Index checks happen after length checks. Unknown target IDs are ignored. */
static inline void
venice_rxwatch_record(struct venice_rxwatch *r, uint16_t id, const uint8_t *args, uint8_t len)
{
#define VRX_ARG(i) venice_wmi_r32(args + (i) * 4u)
#define VRX_LEN(n) do { if (len != ((n) * 4u)) { r->bad_len++; return; } } while (0)
	uint32_t k, val;
	r->records++;
	switch (id) {
	case 0x83a9u: /* firmware WMI_CMD_RX */
		VRX_LEN(3);
		if (VRX_ARG(0) == VENICE_WMI_CMD_START_SCAN) r->start++;
		break;
	case 0x83b4u: /* firmware WMI_EVT_SEND, before CE2 reception */
		VRX_LEN(4);
		val = venice_rx_event_id(VRX_ARG(0));
		if (val == 0x6001u) r->old_event++;
		if (VRX_ARG(0) >> 24) {
			r->event_high++;
			if (val == VENICE_WMI_EVT_MGMT_RX) r->mgmt_high++;
			break;
		}
		if (val == VENICE_WMI_EVT_MGMT_RX) r->mgmt++;
		if (val == 0x4002u) r->chan++;
		break;
	case 0x0111u: VRX_LEN(8); r->engine++; break;
	case 0x011fu: VRX_LEN(8); r->next++; break;
	case 0x0115u: VRX_LEN(3); r->bcn_rx++; break;
	case 0x0116u: VRX_LEN(4); r->bcn_rx++; break;
	case 0x0132u: VRX_LEN(6); r->bcn_err++; break;
	case 0x6cb7u: case 0x6cb8u:
		VRX_LEN(2);
		r->bcn_checks++;
		if (VRX_ARG(1)) r->bcn_found++;
		break;
	case 0x0870u: case 0x6686u:
		VRX_LEN(8);
		r->bcn_counter++;
		if (VRX_ARG(0) > r->bcn_max) r->bcn_max = VRX_ARG(0);
		break;
	case 0x086fu: case 0x6685u:
		VRX_LEN(8);
		if (VRX_ARG(5) > r->probe_max) r->probe_max = VRX_ARG(5);
		break;
	case 0x5952u: case 0x5955u: case 0x56e8u: case 0x0894u: case 0x09cdu: {
		VRX_LEN(id == 0x5952u ? 8u : id == 0x5955u ? 7u : id == 0x56e8u ? 6u :
		    id == 0x0894u ? 2u : 4u);
		k = VRX_ARG(0);
		if (k >= 2u) { r->other++; break; }
		struct venice_rxwatch_mac *m = &r->mac[k];
		if (id == 0x5952u) {
			m->suspend++;
			m->last = 1u;
			if (VRX_ARG(2)) m->suspend_nonzero++;
		} else if (id == 0x5955u) {
			m->resume++;
			m->last = 2u;
		} else if (id == 0x56e8u) {
			m->cca_samples++;
			if (VRX_ARG(2) > m->rx_time_max) m->rx_time_max = VRX_ARG(2);
		} else {
			m->filt_samples++;
			m->filter = id == 0x0894u ? VRX_ARG(1) : VRX_ARG(3);
		}
		break;
	}
	case 0x44a0u: case 0x44a1u: {
		VRX_LEN(2);
		/* Two observed tdBase values. Their order does not imply band or MAC ID. */
		k = VRX_ARG(0);
		if (k != 0xe0300000u && k != 0xe0600000u) { r->other++; break; }
		struct venice_rxwatch_phy *p = &r->phy[k == 0xe0600000u];
		val = VRX_ARG(1);
		if (id == 0x44a0u) {
			p->chain_samples++;
			p->chain = val;
			if (!val) p->zero_chain++;
		} else {
			p->listen_samples++;
			p->listen = val;
			if (!val) p->zero_listen++;
		}
		break;
	}
	case 0x458du: VRX_LEN(2); r->mask_verify++; if (VRX_ARG(0) != VRX_ARG(1)) r->mask_fail++; break;
	case 0x564eu: VRX_LEN(3); r->filter_set++; r->filter = VRX_ARG(2); break;
	case 0x564fu: VRX_LEN(1); r->filter_set++; r->filter = VRX_ARG(0); break;
	case 0x450eu: VRX_LEN(0); r->deaf_set++; break;
	case 0x450fu: VRX_LEN(0); r->deaf_clear++; break;
	case 0x5953u: VRX_LEN(0); r->suspend_fail++; break;
	case 0x09b8u: VRX_LEN(4); r->stuck++; break;
	case 0x09c7u: VRX_LEN(2); r->stuck++; break;
	case 0x5950u: VRX_LEN(3); r->src++; break;
	case 0x5951u: VRX_LEN(3); r->dst++; break;
	case 0x5682u: case 0x5683u: case 0x5684u: VRX_LEN(4); r->dma_err++; break;
	case 0x568fu: VRX_LEN(5); r->dma_err++; break;
	case 0x0797u: case 0x0798u:
		VRX_LEN(id == 0x0797u ? 2u : 4u);
		r->lna++;
		if (VRX_ARG(0)) r->off++;
		if (id == 0x0797u ? VRX_ARG(1) : VRX_ARG(3)) r->bypass++;
		break;
	case 0x5fe9u:
		VRX_LEN(5);
		r->ani_seen++;
		if (VRX_ARG(1)) r->ani_bypass++;
		if (VRX_ARG(3)) r->ani_enabled++;
		break;
	default: return;
	}
	r->seen++;
#undef VRX_LEN
#undef VRX_ARG
}
#endif
