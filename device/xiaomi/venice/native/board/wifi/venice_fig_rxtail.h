/* SPDX-License-Identifier: APSL-2.0 */
/* Called after the existing credit parser. No packet delivery, copying,
 * allocation, bus access, waits, IRQ changes or logging in this callback. */
#ifndef VENICE_FIG_RXTAIL_H
#define VENICE_FIG_RXTAIL_H
static void __attribute__((noinline,unused))
venice_rxtail(struct venice_rxphases *phases,const uint8_t *frame,
    uint16_t received,uint16_t capacity,uint8_t wmi_ep)
{
	if (!wmi_ep || !frame || received>capacity || received<12u || frame[0]!=wmi_ep) return;
	uint16_t len=venice_wmi_r16(frame+2u);
	const bool tr=(frame[1]&VENICE_HTC_FLAG_RECV_TRAILER)!=0u;
	const uint8_t tail=tr?frame[4]:0u;
	if (len>received-8u || len<4u+tail || (tr && tail<4u)) return;
	const uint8_t *wmi=frame+8u;
	if(venice_wmi_r32(wmi)!=VENICE_WMI_EVT_DIAG_EVENT) return;
	struct venice_rxphase *r=&phases->phase[2];
	if(r->frames+r->missed>=32u){r->missed++;return;}
	len=(uint16_t)(len-tail);
	uint32_t base=0;
	if(len<64u || venice_wmi_r16(wmi+6u)!=VENICE_WMI_TLV_ARRAY_BYTE ||
	    !venice_wmi_extract_diag_base_ts(wmi,len,&base,NULL)) {r->missed++;return;}
	struct venice_fwlog_hist_sink sink={.mci=&phases->trailing_mci,.rxphase=r};
	(void)venice_fwlog_v2_parse_frame_sink_ex(wmi,len,&sink,NULL,NULL,base,true,NULL,NULL,NULL);
}
#endif
