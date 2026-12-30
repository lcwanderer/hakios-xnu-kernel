/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * cellular_sm.h -- Pure-integer QMI cellular bring-up state machine:
 *   QMI_UIM (slot/ICCID/IMSI) -> QMI_DMS (Online) -> QMI_NAS (5G NR/LTE attach,
 *   MCC/MNC carrier, RSRP->bars) -> QMI_WDA_SET_DATA_FORMAT (Raw-IP + QMAP v5
 *   gate!) -> QMI_WDS (Bind Mux + Start Network + IPv4/IPv6 + DNS) ->
 *   QMI_WMS (SMS raw send/read) + QMI_IMSD (81voltd-style VoLTE hook; NO CS).
 */
#ifndef VENICE_CELLULAR_SM_H
#define VENICE_CELLULAR_SM_H

#include "qrtr_qmi_codec.h"
#include "qmap_v5.h"

/* ---- QMI Message IDs ---- */
/* UIM (0x0b) */
#define QMI_UIM_READ_TRANSPARENT_REQ        0x0020u
#define QMI_UIM_GET_CARD_STATUS_REQ         0x002fu
/* DMS (0x02) */
#define QMI_DMS_GET_OPERATING_MODE_REQ      0x002du
#define QMI_DMS_SET_OPERATING_MODE_REQ      0x002eu
#define DMS_OP_MODE_ONLINE                  0x00u
#define DMS_OP_MODE_LOW_POWER               0x01u
/* NAS (0x03) */
#define QMI_NAS_GET_SERVING_SYSTEM_REQ      0x0024u
#define QMI_NAS_SET_SYS_SEL_PREF_REQ        0x0033u
#define QMI_NAS_GET_SYS_INFO_REQ            0x004du
#define QMI_NAS_GET_SIGNAL_INFO_REQ         0x004fu
/* WDA (0x1a) */
#define QMI_WDA_SET_DATA_FORMAT_REQ         0x0020u
#define QMI_WDA_LINK_PROTO_RAW_IP           0x02u
#define QMI_WDA_AGG_PROTO_QMAP_V5           0x09u
#define QMI_WDA_EP_TYPE_BAM_DMUX            0x01u
#define QMI_WDA_EP_TYPE_HSUSB               0x02u
#define QMI_WDA_EP_TYPE_PCIE                0x03u
#define QMI_WDA_EP_TYPE_EMBEDDED            0x05u /* IPA GSI embedded endpoint */
/* WDS (0x01) */
#define QMI_WDS_START_NETWORK_REQ           0x0020u
#define QMI_WDS_STOP_NETWORK_REQ            0x0021u
#define QMI_WDS_GET_CURRENT_SETTINGS_REQ    0x002du
#define QMI_WDS_BIND_MUX_DATA_PORT_REQ      0x00a2u
/* WMS (0x05) */
#define QMI_WMS_RAW_SEND_REQ                0x0020u
#define QMI_WMS_RAW_READ_REQ                0x0022u
/* IMSD (0x12) - 81voltd/openimsd style VoLTE control */
#define QMI_IMSD_GET_REG_STATUS_REQ         0x0020u
#define QMI_IMSD_SET_VOLTE_PREF_REQ         0x0021u
#define QMI_IMSD_VOICE_MODE_VOLTE           1u
#define QMI_IMSD_VOICE_MODE_CS_2G3G         2u /* REJECTED: 2G/3G retired */

/* Radio Access Technologies */
enum cell_rat {
	CELL_RAT_NONE     = 0,
	CELL_RAT_LTE      = 8,
	CELL_RAT_NR5G     = 12,
	CELL_RAT_NR5G_NSA = 13  /* EN-DC: LTE anchor + NR5G leg */
};

enum cell_state {
	CELL_ST_IDLE = 0,
	CELL_ST_UIM_READY,
	CELL_ST_DMS_ONLINE,
	CELL_ST_NAS_ATTACHED,
	CELL_ST_WDA_QMAP_V5_OK,
	CELL_ST_WDS_MUX_BOUND,
	CELL_ST_WDS_DATA_UP,
	CELL_ST_AIRPLANE
};

enum cell_ims_state {
	CELL_IMS_UNREGISTERED = 0,
	CELL_IMS_REGISTERING,
	CELL_IMS_REGISTERED_VOLTE
};

struct cell_carrier_info {
	uint16_t mcc;
	uint16_t mnc;
	char     name[32];
};

struct cell_ip_settings {
	bool     has_v4;
	uint32_t v4_addr;      /* network-order bytes packed BE/LE as raw 4 bytes */
	uint32_t v4_gw;
	uint32_t v4_mask;
	uint32_t v4_dns1;
	uint32_t v4_dns2;
	bool     has_v6;
	uint8_t  v6_addr[16];
	uint8_t  v6_prefix_len;
	uint8_t  v6_dns1[16];
	uint8_t  v6_dns2[16];
	bool     has_pcscf_v4;
	uint32_t pcscf_v4;
	bool     has_pcscf_v6;
	uint8_t  pcscf_v6[16];
	bool     has_mtu;
	uint16_t mtu;
};

/* DT-verified SM8950 (venice) Modem PAS & IPA firmware carveout bounds */
#define VENICE_MPSS_BASE_PA             0x89e00000ULL
#define VENICE_MPSS_END_PA              0x98400000ULL /* exclusive, 230 MiB */
#define VENICE_MPSS_DTB_BASE_PA         0x98400000ULL
#define VENICE_MPSS_DTB_END_PA          0x98480000ULL /* exclusive, 512 KiB */
#define VENICE_IPA_GSI_BASE_PA_DT       0x99590000ULL /* ipa_gsi_region@99590000 (phandle 0x3a4) */
#define VENICE_IPA_GSI_END_PA_DT        0x9959c000ULL /* exclusive, 48 KiB */
#define VENICE_IPA_GSI_FW_MAX_BYTES     49152u

enum cell_pas_region {
	CELL_PAS_MPSS_MAIN = 0,
	CELL_PAS_MPSS_DTB  = 1,
	CELL_PAS_IPA_GSI   = 2
};

struct cell_pas_seg {
	uint64_t paddr;
	uint64_t memsz;
};

/* NAS mode preference flags (LTE/NR5G only; retired 2G/3G excluded) */
#define QMI_NAS_MODE_PREF_LTE           (1u << 4)
#define QMI_NAS_MODE_PREF_NR5G          (1u << 7)
#define QMI_NAS_MODE_PREF_LEGACY_CS     ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 3))

struct cell_sms_msg {
	uint8_t  format;       /* 6 = 3GPP GW-PP */
	uint16_t pdu_len;
	uint8_t  pdu[256];
};

struct cell_sm {
	enum cell_state        state;
	uint16_t               next_txn;
	uint8_t                sim_slot;
	bool                   sim_present;
	bool                   pin_locked;
	char                   iccid[24];
	char                   imsi[20];
	uint8_t                op_mode;
	bool                   airplane_mode;
	bool                   data_enabled;
	bool                   nas_registered;
	bool                   roaming;
	enum cell_rat          rat;
	bool                   endc_available;
	uint16_t               mcc;
	uint16_t               mnc;
	uint8_t                mnc_digits;
	uint32_t               tac;
	uint64_t               cell_id;
	char                   iso_country_code[4];
	char                   carrier_name[32];
	int16_t                rsrp_dbm;
	int16_t                rsrq_db;
	int16_t                snr_tenth_db;
	uint8_t                signal_bars;       /* 0..4 iOS bars */
	bool                   wda_raw_ip_ok;
	bool                   wda_qmap_v5_ok;
	uint8_t                mux_id;
	uint8_t                ims_mux_id;
	uint32_t               ep_type;
	uint32_t               iface_id;
	uint32_t               pkt_data_handle;
	uint32_t               ims_pkt_data_handle;
	bool                   wds_up;
	bool                   ims_wds_up;
	struct cell_ip_settings ip;
	struct cell_ip_settings ims_ip;
	enum cell_ims_state    ims_state;
	bool                   volte_enabled;
	uint32_t               adsp_voice_stream_id;
	uint32_t               last_qmi_err;
	uint32_t               wds_blocked_no_wda;
	uint32_t               cs_voice_rejected;
};

/* Lookup ISO 3166-1 alpha-2 country code from MCC (returns "" if unknown). */
const char *cell_lookup_iso_country(uint16_t mcc);

void cell_sm_init(struct cell_sm *sm, uint8_t sim_slot, uint8_t mux_id, uint32_t iface_id);

/* Pure-integer RSRP (dBm) -> iOS 0..4 signal bars mapping. */
uint8_t cell_rsrp_to_bars(int16_t rsrp_dbm, bool registered);

/* Lookup carrier name by MCC/MNC (pure static table, no allocations). */
const char *cell_lookup_carrier(uint16_t mcc, uint16_t mnc);

/* Decode 3GPP TS 24.008 3-byte BCD PLMN (MCC1|MCC2, MNC3|MCC3, MNC2|MNC1). */
int cell_decode_plmn_bcd(const uint8_t bcd[3], uint16_t *mcc_out,
			 uint16_t *mnc_out, uint8_t *mnc_digits_out);

/* QMI Request builders */
int cell_build_uim_get_card_status(struct cell_sm *sm, uint8_t *out, uint32_t cap, uint32_t *len);
int cell_build_uim_read_iccid(struct cell_sm *sm, uint8_t *out, uint32_t cap, uint32_t *len);
int cell_build_uim_read_imsi(struct cell_sm *sm, uint8_t *out, uint32_t cap, uint32_t *len);
int cell_build_dms_get_op_mode(struct cell_sm *sm, uint8_t *out, uint32_t cap, uint32_t *len);
int cell_build_dms_set_op_mode(struct cell_sm *sm, uint8_t mode, uint8_t *out, uint32_t cap, uint32_t *len);
int cell_build_nas_get_serving_system(struct cell_sm *sm, uint8_t *out, uint32_t cap, uint32_t *len);
int cell_build_nas_get_sys_info(struct cell_sm *sm, uint8_t *out, uint32_t cap, uint32_t *len);
int cell_build_nas_set_sys_sel_pref(struct cell_sm *sm, uint16_t mode_pref,
				    uint8_t *out, uint32_t cap, uint32_t *len);
int cell_build_nas_get_signal_info(struct cell_sm *sm, uint8_t *out, uint32_t cap, uint32_t *len);
int cell_build_wda_set_data_format(struct cell_sm *sm, uint32_t dl_max_dgrams, uint32_t dl_max_size,
				   uint8_t *out, uint32_t cap, uint32_t *len);
/* HARD GATE: returns CELL_ESTATE if WDA Raw-IP + QMAP v5 has not succeeded! */
int cell_build_wds_bind_mux(struct cell_sm *sm, uint8_t *out, uint32_t cap, uint32_t *len);
int cell_build_wds_bind_mux_id(struct cell_sm *sm, uint8_t mux_id, uint8_t *out, uint32_t cap, uint32_t *len);
int cell_build_wds_start_network(struct cell_sm *sm, const char *apn, uint8_t ip_family,
				 uint8_t *out, uint32_t cap, uint32_t *len);
int cell_build_wds_stop_network(struct cell_sm *sm, uint8_t *out, uint32_t cap, uint32_t *len);
int cell_build_wds_get_settings(struct cell_sm *sm, uint8_t *out, uint32_t cap, uint32_t *len);
int cell_build_wms_raw_send(struct cell_sm *sm, const struct cell_sms_msg *sms,
			    uint8_t *out, uint32_t cap, uint32_t *len);
/* HARD GATE: rejects CELL_IMSD_VOICE_MODE_CS_2G3G (returns CELL_EOPNOTSUPP). */
int cell_build_imsd_set_volte(struct cell_sm *sm, uint8_t voice_mode,
			      uint8_t *out, uint32_t cap, uint32_t *len);

/* Pure-integer Modem PAS segment bounds & non-overlap validator against SM8950 DT carveouts. */
int cell_pas_validate_segments(enum cell_pas_region region,
			       const struct cell_pas_seg *segs,
			       uint32_t count);

/* Compute 4 KiB page-aligned [min_pa_4k, min_pa_4k + span_4k) matching mdt_loader.ko qcom_mdt_pas_init. */
int cell_pas_compute_span_4k(enum cell_pas_region region,
			     const struct cell_pas_seg *segs,
			     uint32_t count,
			     uint64_t *out_min_pa_4k,
			     uint64_t *out_span_4k);

/* QMI Response handlers (update `sm` state strictly after checking result TLV). */
int cell_handle_uim_card_status(struct cell_sm *sm, const uint8_t *msg, uint32_t len);
int cell_handle_uim_read_iccid(struct cell_sm *sm, const uint8_t *msg, uint32_t len);
int cell_handle_uim_read_imsi(struct cell_sm *sm, const uint8_t *msg, uint32_t len);
int cell_handle_dms_get_op_mode(struct cell_sm *sm, const uint8_t *msg, uint32_t len);
int cell_handle_dms_set_op_mode(struct cell_sm *sm, uint8_t req_mode, const uint8_t *msg, uint32_t len);
int cell_handle_nas_serving_system(struct cell_sm *sm, const uint8_t *msg, uint32_t len);
int cell_handle_nas_sys_info(struct cell_sm *sm, const uint8_t *msg, uint32_t len);
int cell_handle_nas_signal_info(struct cell_sm *sm, const uint8_t *msg, uint32_t len);
int cell_handle_wda_set_data_format(struct cell_sm *sm, const uint8_t *msg, uint32_t len);
int cell_handle_wds_bind_mux(struct cell_sm *sm, const uint8_t *msg, uint32_t len);
int cell_handle_wds_start_network(struct cell_sm *sm, const uint8_t *msg, uint32_t len);
int cell_handle_wds_stop_network(struct cell_sm *sm, const uint8_t *msg, uint32_t len);
int cell_handle_wds_get_settings(struct cell_sm *sm, const uint8_t *msg, uint32_t len);
int cell_handle_wds_start_network_ims(struct cell_sm *sm, const uint8_t *msg, uint32_t len);
int cell_handle_wds_get_settings_ims(struct cell_sm *sm, const uint8_t *msg, uint32_t len);
int cell_handle_wms_raw_read(const uint8_t *msg, uint32_t len, struct cell_sms_msg *out);
int cell_handle_imsd_reg_status(struct cell_sm *sm, const uint8_t *msg, uint32_t len);

/* Orchestrate next real QMI request in UIM->DMS->NAS->WDA->WDS bring-up sequence.
 * Returns CELL_OK with encoded QMI msg + target `svc_id_out` / `msg_id_out`,
 * or CELL_ESTATE when waiting/airplane/no-SIM/already-up (zero fake attach!). */
int cell_sm_build_next_step(struct cell_sm *sm, const char *apn,
			    uint8_t *svc_id_out, uint16_t *msg_id_out,
			    uint8_t *out, uint32_t cap, uint32_t *len);
int cell_sm_handle_response(struct cell_sm *sm, uint8_t svc_id, uint16_t msg_id,
			    const uint8_t *msg, uint32_t len);

#include "mpss_transport.h"

#endif /* VENICE_CELLULAR_SM_H */
