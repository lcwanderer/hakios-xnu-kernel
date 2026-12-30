/* SPDX-License-Identifier: APSL-2.0 */
/* Data20 0x100784cb. No payload storage, identity logging or device I/O.
 * Phases are assigned at host reception, not by guessed firmware timing. */
#ifndef VENICE_FIG_RXPHASE_H
#define VENICE_FIG_RXPHASE_H
struct venice_rxphase {
	uint32_t frames, records, missed, corrupt, bad, selected, first, last;
	uint32_t chan, mgmt, beacons, found, cca, rx, tx, cu, busy;
	uint32_t freq, unknown, mask_on, mask_off, ani, ani_on;
	uint32_t fcs_ok, fcs_scan_fail, saved_fail, keep, keep_ok, cal_ok, fallback;
	uint32_t fixed, run, done, report, rc_nonzero, skip, full;
};
struct venice_rxphases {
	struct venice_rxphase phase[3];
	struct venice_fig_mci trailing_mci;
};

static void __attribute__((noinline,unused))
venice_rxphase_record(struct venice_rxphase *r, uint32_t stamp, uint16_t id,
    const uint8_t *args, uint8_t len)
{
#define RXPH_ARG(i) venice_wmi_r32(args + (i) * 4u)
#define RXPH_CHECK(n) do { if (len != (n) * 4u) { r->bad++; return; } } while (0)
	if (!r->records) r->first=stamp;
	r->last=stamp;
	r->records++;
	switch (id) {
	case 0x83b4u:
		RXPH_CHECK(4);
		if (RXPH_ARG(0)==VENICE_WMI_EVT_CHAN_INFO) r->chan++;
		if (RXPH_ARG(0)==VENICE_WMI_EVT_MGMT_RX) r->mgmt++;
		break;
	case 0x6cb7u: case 0x6cb8u:
		RXPH_CHECK(2); r->beacons++; if (RXPH_ARG(1)) r->found++;
		break;
	case 0x56e8u:
		RXPH_CHECK(6);r->cca++;if (RXPH_ARG(2)) r->rx++;
		if (RXPH_ARG(4)) r->tx++;
		break;
	case 0x6738u:
		RXPH_CHECK(6);r->cu++;
		if (RXPH_ARG(1) && RXPH_ARG(1) <= 0x7fffffffu &&
		    RXPH_ARG(4) <= 0x7fffffffu && RXPH_ARG(4)>=RXPH_ARG(1)-1u) r->busy++;
		break;
	case 0x6627u: {
		static const uint16_t channels[]={2412,2437,2462,5180,5200,5220,5240,5745,5765,5785,5805};
		RXPH_CHECK(7);
		unsigned i;
		for(i=0;i<11u && channels[i]!=RXPH_ARG(6);i++) {}
		if (i==11u) r->unknown++;
		else r->freq|=1u<<i;
		break;
	}
	case 0x09cdu:
		RXPH_CHECK(4);
		if (RXPH_ARG(2)==0x14u && RXPH_ARG(3)==0x0a902407u) r->mask_on++;
		if (!RXPH_ARG(2) && RXPH_ARG(3)==0x102407u) r->mask_off++;
		break;
	case 0x5fe9u:
		RXPH_CHECK(5);r->ani++; if (RXPH_ARG(3)) r->ani_on++;
		break;
	case 0x6644u:
		RXPH_CHECK(6); if (!RXPH_ARG(5)) r->fcs_ok++; break;
	case 0x6642u: RXPH_CHECK(4); r->fcs_scan_fail++; break;
	case 0x6643u: RXPH_CHECK(5); r->saved_fail++; break;
	case 0x07b7u: case 0x5626u:
		RXPH_CHECK(5); r->keep++;
		if (RXPH_ARG(2)==1u) r->keep_ok++;
		if (RXPH_ARG(4)==1u) r->cal_ok++;
		break;
	case 0x804cu: RXPH_CHECK(0); r->fallback++; break;
	case 0x4c4au: RXPH_CHECK(4); r->fixed++; break;
	case 0x4c4bu: RXPH_CHECK(5); r->run++; break;
	case 0x4c4cu: RXPH_CHECK(1); r->done++; break;
	case 0x4c5au: RXPH_CHECK(4); r->report++; if(RXPH_ARG(0)) r->rc_nonzero++; break;
	case 0x82e1u: case 0x82e2u: RXPH_CHECK(1); r->skip++; break;
	case 0x82e4u: RXPH_CHECK(1); r->full++; break;
	default: return;
	}
	r->selected++;
#undef RXPH_ARG
#undef RXPH_CHECK
}
#endif
