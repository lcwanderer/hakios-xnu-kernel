/* SPDX-License-Identifier: APSL-2.0 */
/* Fig-v2 station multi-config, scoped to the cold-calibrated Venice profile.
 * No new config words: use the eight fields of the pinned R1257 vector.
 * Android branch, service translation, slot references and TLVs are checked
 * in docs/venice-r1300/radio/verify.py against this board's original module. */
#ifndef VENICE_FIG_P185_H
#define VENICE_FIG_P185_H
#define VENICE_P185_MULTI_CMD 0x2900bu
#define VENICE_P185_MULTI_TAG 0x4c7u
#define VENICE_P185_MULTI_SVC 185u
#define VENICE_P185_MULTI_BODY 296u
#define VENICE_P185_MULTI_LEN 308u
#define VENICE_P185_SETTLE_US 15000u
#define VENICE_P185_FW "WLAN.CNG.1.0-02416-QCACNGSWPL_V1_V2_SILICONZ-1.179399.100"
_Static_assert(VENICE_P179_COEX8_COUNT == 8u, "review defaults if stock row count changes");
_Static_assert(8u + 36u * VENICE_P179_COEX8_COUNT == VENICE_P185_MULTI_BODY, "coex TLV size");

struct venice_p185 {
	uint16_t endpoint_bytes, credit_bytes;
	bool profile, abi, vdev, peer, confirmed, control_failed, attempted, submitted;
	/* Only a completed, stock-order HTT1 then WMI2 connect can set this. */
	bool htt1_wmi2;
};

static inline bool
venice_p185_service(const struct venice_wmi_svc_state *s)
{
	return s && s->sr_ok && s->sr_len==340u && s->sr_bm_len==128u &&
	    s->ext_ok && s->svca_len==80u && s->ext2_words==12u &&
	    venice_wmi_svc_host_enabled(s,VENICE_P185_MULTI_SVC);
}

static inline bool
venice_p185_identity(uint32_t ep_id, uint32_t soc, uint32_t cap_soc,
    uint32_t chip, uint32_t board, uint64_t sku, const char *fw)
{
	return ep_id==0x111117cbu && soc==0x402b0200u && cap_soc==soc &&
	    chip==2u && board==0xffu && sku==1u && fw && !strcmp(fw,VENICE_P185_FW);
}

static inline bool
venice_p185_time_left(uint64_t now, uint64_t deadline)
{
	return deadline>now && deadline-now>=VENICE_P185_SETTLE_US;
}

/* Pack the same 0x20a records used by the existing single-command packer.
 * The stock outer TLV contains no count word; its array size is in bytes. */
static uint16_t __attribute__((noinline,unused))
venice_p185_pack(uint8_t *out, uint16_t capacity, uint8_t ep,
    const struct venice_wmi_svc_state *svc)
{
	if (!out || capacity<VENICE_P185_MULTI_LEN || !ep || ep>=9u ||
	    !venice_p185_service(svc)) return 0u;
	venice_wmi_tlv_hdr(out+12u,VENICE_P185_MULTI_TAG,0u);
	venice_wmi_tlv_hdr(out+16u,VENICE_WMI_TLV_ARRAY_STRUC,288u);
	for (unsigned i=0; i<VENICE_P179_COEX8_COUNT; ++i) {
		uint8_t *p=out + 20u + 36u*i;
		const struct venice_p179_coex_entry *c=&venice_p179_coex8_table[i];
		venice_wmi_tlv_hdr(p,VENICE_WMI_TLV_COEX_CONFIG,32u);
		venice_wmi_w32(p+4u,0u); /* local station VDEV */
		venice_wmi_w32(p+8u,c->type);
		for (unsigned j=0; j<6u; ++j) venice_wmi_w32(p+12u+4u*j,c->args[j]);
	}
	return venice_wmi_wrap_htc(out,ep,VENICE_P185_MULTI_CMD,VENICE_P185_MULTI_BODY);
}

/* Called only in the old first eligible COEX-EXT slot. Reserve once even
 * when refusing a late, failed or unconfirmed control transaction. */
static inline uint16_t
venice_p185_prepare(struct venice_p185 *g, const struct venice_wmi_svc_state *svc,
    uint8_t *out, uint16_t capacity, uint8_t ep, uint8_t credits, bool valid,
    bool stopped, uint64_t now, uint64_t deadline)
{
	if (!g || !g->profile || g->attempted || g->submitted) return 0u;
	g->attempted=true;
	if (stopped || !valid || !venice_p185_time_left(now,deadline) || !g->abi ||
	    !g->vdev || !g->peer || !g->confirmed || g->control_failed ||
	    ep != (g->htt1_wmi2 ? 2u : 1u) || !credits || g->endpoint_bytes<VENICE_P185_MULTI_LEN ||
	    g->credit_bytes<VENICE_P185_MULTI_LEN) return 0u;
	return venice_p185_pack(out,capacity,ep,svc);
}
#endif
