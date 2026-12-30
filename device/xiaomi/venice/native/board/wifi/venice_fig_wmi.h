/* SPDX-License-Identifier: APSL-2.0 */
/* Minimal, exact WCN8841 (Fig v2) WMI TLV control-plane codecs.
 * Every WMI command/event ID, TLV tag, and struct offset is verified directly
 * against stock qca_cld3_fig_v2.ko (SHA-256 644a7c74...):
 *   - wmi_tlv_attach (0xfdbf8..0xfdc70):
 *       WMI_SERVICE_READY_EVENTID      = 0x0001
 *       WMI_READY_EVENTID              = 0x0002
 *       WMI_SERVICE_AVAILABLE_EVENTID  = 0x0003
 *       WMI_SCAN_EVENTID               = 0x3001
 *       WMI_SERVICE_READY_EXT_EVENTID  = 0x4009
 *       WMI_SERVICE_READY_EXT2_EVENTID = 0x4022
 *       WMI_MGMT_RX_EVENTID            = 0x7001 (index 14 @ 0xfdd08..0xfdd0c)
 *   - init_cmd_send_tlv (0xee9bc..0xef568): WMI_INIT_CMDID=0x0001,
 *       fixed_param tag=0x4a len=0x1c, res_cfg tag=0x4b len=0x15c,
 *       mem_chunk tag=0x4c len=0x10 inside array tag=0x12
 *   - extract_num_mem_reqs_tlv (0xee84c), extract_host_mem_req_tlv (0xee8c8)
 *   - ready_extract_init_status_tlv (0xef648), ready_extract_mac_addr_tlv (0xef698)
 *   - send_vdev_create_cmd_tlv (0xe3e78..0xe40c8): WMI_VDEV_CREATE_CMDID=0x5001,
 *       fixed_param tag=0x56 len=0x34, streams array tag=0x12 (entry tag=0x19b len=0xc)
 *   - send_scan_start_cmd_tlv (0xe70c0..0xe7a3c): WMI_START_SCAN_CMDID=0x3001,
 *       fixed_param tag=0x4d len=0xa8, chan_list array tag=0x10
 *   - extract_vdev_scan_ev_param_tlv (0xf0634), extract_mgmt_rx_params_tlv (0xf031c)
 *   - htc_rx_completion_handler (0xff04..0xff2c): HTC_FLAGS_RECV_TRAILER=0x02
 */
#ifndef VENICE_FIG_WMI_H
#define VENICE_FIG_WMI_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define VENICE_HTC_FLAG_NEED_CREDIT_UPD  0x01u
#define VENICE_HTC_FLAG_RECV_TRAILER     0x02u
#define VENICE_HTC_RECORD_CREDITS        1u

#define VENICE_WMI_CMD_INIT              0x0001u
#define VENICE_WMI_CMD_START_SCAN        0x3001u
#define VENICE_WMI_CMD_STOP_SCAN         0x3002u
#define VENICE_WMI_CMD_SCAN_CHAN_LIST    0x3003u
#define VENICE_WMI_CMD_PDEV_SET_REGDOMAIN 0x4001u
#define VENICE_WMI_CMD_PDEV_SET_PARAM     0x4003u
#define VENICE_WMI_CMD_PDEV_SET_BASE_MACADDR 0x400du
#define VENICE_WMI_CMD_PDEV_GET_TEMPERATURE 0x4010u /* ath12k/wmi.h: 0x400d..0x4010 */
#define VENICE_WMI_CMD_PDEV_SET_HW_MODE  0x401eu
#define VENICE_WMI_CMD_PDEV_SET_DUAL_MAC_CONFIG 0x401fu /* send_pdev_set_dual_mac_config_cmd_tlv @ 0x645724 */
#define VENICE_WMI_CMD_PDEV_SET_ANTENNA_MODE 0x4020u
#define VENICE_WMI_CMD_FEATURE_SET        0x404du /* feature_set_cmd_send_tlv @ 0x0fba48 */
#define VENICE_WMI_CMD_VDEV_CREATE       0x5001u
#define VENICE_WMI_CMD_VDEV_DELETE       0x5002u
#define VENICE_WMI_CMD_VDEV_SET_PARAM    0x5008u
#define VENICE_WMI_CMD_VDEV_SET_NSS_CHAIN_PARAMS 0x5021u /* send_vdev_nss_chain_params_cmd_tlv @ 0x0e4214 */
#define VENICE_WMI_CMD_PEER_CREATE       0x6001u
#define VENICE_WMI_CMD_PEER_DELETE       0x6002u
#define VENICE_WMI_CMD_STA_PS_MODE       0x9001u
#define VENICE_WMI_CMD_SET_ELNA_BYPASS   0x1d01bu /* send_set_elna_bypass_cmd_tlv @ 0x617094 */
#define VENICE_WMI_CMD_REQUEST_STATS     0x16001u /* WMI_GRP_STATS = 0x16 */
#define VENICE_WMI_STAT_PDEV             0x0004u  /* WMI_REQUEST_PDEV_STAT */
#define VENICE_WMI_CMD_SET_CURRENT_COUNTRY 0x3a001u /* 0x0a001u is WMI_PDEV_DFS_ENABLE_CMDID (tag 0xb1) */
#define VENICE_WMI_CMD_MODEM_POWER_STATE 0x29001u
#define VENICE_WMI_CMD_COEX_CONFIG       0x29003u /* send_coex_config_cmd_tlv @ 0x0efc40 */
#define VENICE_WMI_CMD_COEX_MULTI_CONFIG 0x2900bu /* send_coex_multi_config_cmd_tlv @ 0x0ef74c */

#define VENICE_WMI_COEX_CFG_BTC_MODE     0x0cu    /* MISLABELED legacy macro: 0x0c is WMI_COEX_CONFIG_TX_POWER (BTC_MODE is 0x18); value/name kept for compatibility */
#define VENICE_WMI_DUAL_MAC_DBS_BIT      0x80000000u /* policy_mgr_get_updated_{scan,fw_mode}_config */

#define VENICE_WMI_PDEV_PARAM_TX_CHAIN_MASK 0x01u
#define VENICE_WMI_PDEV_PARAM_RX_CHAIN_MASK 0x02u
#define VENICE_WMI_PDEV_PARAM_ANI_ENABLE    0x25u /* hdd_pre_enable_configure @ 0x233e1c */
#define VENICE_WMI_PDEV_PARAM_MEM_DEEP_SLEEP 0x34u /* sme_set_enable_mem_deep_sleep @ 0x36249c */
#define VENICE_WMI_PDEV_PARAM_TX_CHAIN_MASK_2G 0x48u /* wlan_mlme_configure_chain_mask @ 0x175460 */
#define VENICE_WMI_PDEV_PARAM_RX_CHAIN_MASK_2G 0x49u /* wlan_mlme_configure_chain_mask @ 0x175480 */
#define VENICE_WMI_PDEV_PARAM_TX_CHAIN_MASK_5G 0x4au /* wlan_mlme_configure_chain_mask @ 0x1754a0 */
#define VENICE_WMI_PDEV_PARAM_RX_CHAIN_MASK_5G 0x4bu /* wlan_mlme_configure_chain_mask @ 0x1754c0 */
#define VENICE_WMI_PDEV_PARAM_TX_CHAINMASK_1SS 0x4du /* hdd_pre_enable_configure @ 0x233d2c */
#define VENICE_WMI_PDEV_PARAM_MGMT_MAX_RETRY   0x6du /* hdd_pre_enable_configure @ 0x233d44 (def 15) */
#define VENICE_WMI_PDEV_PARAM_ENABLE_TX_SCH_DELAY 0x88u /* hdd_set_fw_params @ 0x219ec4 */
#define VENICE_WMI_PDEV_PARAM_CCK_TX_FIR_OVERRIDE 0x97u /* sme_set_cck_tx_fir_override @ 0x3624d0 */
#define VENICE_WMI_PDEV_PARAM_ANTENNA_DIVERSITY   0x98u /* hdd_set_fw_params @ 0x219e84 (val 1) */
#define VENICE_WMI_PDEV_PARAM_DTIM_SEL_DIVERSITY  0x9du /* hdd_set_fw_params @ 0x219ea0 (def 5) */
#define VENICE_WMI_PDEV_PARAM_ENABLE_SEC_RATE     0xa0u /* hdd_set_fw_params @ 0x219f10 (def 0x17) */
#define VENICE_WMI_PDEV_PARAM_MWS_COEX_A4      0xa4u /* hdd_features_init @ 0x233ff8 */
#define VENICE_WMI_PDEV_PARAM_MWS_COEX_A5      0xa5u /* hdd_features_init @ 0x234010 */
#define VENICE_WMI_PDEV_PARAM_MGMT_6GHZ_RATE   0xc0u /* hdd_pre_enable_configure @ 0x233d7c */
#define VENICE_WMI_PDEV_PARAM_MWS_COEX_C1      0xc1u /* hdd_features_init @ 0x234028 */
#define VENICE_WMI_PDEV_PARAM_MWS_COEX_C2      0xc2u /* hdd_features_init @ 0x23403c */
#define VENICE_WMI_PDEV_PARAM_DFS_CHAN_AGEOUT  0xc3u /* hdd_set_fw_params @ 0x219f5c */
#define VENICE_WMI_PDEV_PARAM_SAP_XLNA_BYPASS  0xc4u /* hdd_set_fw_params @ 0x219f38 */
#define VENICE_WMI_PDEV_PARAM_ILP_CONFIG       0xcau /* fwol_set_ilp_config @ 0x61401c */
#define VENICE_WMI_PDEV_PARAM_HW_ASSIST        0xcfu /* fwol_configure_hw_assist @ 0x6140e0 */
#define VENICE_WMI_PDEV_PARAM_OFDM_SCRAM_SEED  0xdbu /* hdd_set_fw_params @ 0x219ee8 */
#define VENICE_WMI_PDEV_PARAM_REDUCE_PWR_SCAN  0xf3u /* wma_send_reduce_pwr_scan_mode @ 0x3c6e54 */

#define VENICE_WMI_VDEV_PARAM_RTS_THRESH    0x01u
#define VENICE_WMI_VDEV_PARAM_FRAG_THRESH   0x02u
#define VENICE_WMI_VDEV_PARAM_TX_STREAMS    0x12u
#define VENICE_WMI_VDEV_PARAM_RX_STREAMS    0x13u
#define VENICE_WMI_VDEV_PARAM_NSS           0x1eu
#define VENICE_WMI_VDEV_PARAM_TX_CHAINMASK_CCK 0xcbu /* wma_vdev_set_cck_param @ 0x39ab6c */

#define VENICE_WMI_EVT_SERVICE_READY     0x0001u
#define VENICE_WMI_EVT_READY             0x0002u
#define VENICE_WMI_EVT_SERVICE_AVAIL     0x0003u
#define VENICE_WMI_EVT_SCAN              0x3001u
#define VENICE_WMI_EVT_SCAN_ALT          0x3002u
#define VENICE_WMI_EVT_CHAN_INFO         0x4002u
#define VENICE_WMI_EVT_PDEV_TEMPERATURE  0x4008u /* ath12k/wmi.h: 0x4002..0x4009 */
#define VENICE_WMI_EVT_SERVICE_READY_EXT 0x4009u
#define VENICE_WMI_EVT_HW_MODE_RESP      0x4010u
#define VENICE_WMI_EVT_SERVICE_READY_EX2 0x4022u
#define VENICE_WMI_EVT_MGMT_RX           0x7001u
#define VENICE_WMI_EVT_PEER_CREATE_CONF  0x601au
#define VENICE_WMI_EVT_FW_CAPS_B00B      0xb00bu
#define VENICE_WMI_EVT_STATS_RESP        0x16002u
#define VENICE_WMI_EVT_LOG_SUPPORTED     0x16005u
#define VENICE_WMI_EVT_DEBUG_MESG        0x1d003u /* WMI_GRP_MISC = 0x1d */
#define VENICE_WMI_EVT_UPDATE_STATS      0x1d004u
#define VENICE_WMI_EVT_DEBUG_PRINT       0x1d005u
#define VENICE_WMI_EVT_DIAG_DATA_CONT    0x1d00du
#define VENICE_WMI_EVT_DIAG_EVENT        0x1d011u
#define VENICE_WMI_EVT_VDEV_CAPS_1D021   0x1d021u
#define VENICE_WMI_EVT_27007             0x27007u
#define VENICE_WMI_EVT_REG_CHAN_3A001    0x3a001u

#define VENICE_WMI_SVC_COEX_MULTI_CFG    185u /* host 185 -> wire 397 (0x18d, EXT2[4] bit 13) */
#define VENICE_WMI_SVC_MGMT_RX_SRNG      326u /* 0x146: target_if_mgmt_rx_srng_update_support @ 0x6663d8 */
#define VENICE_WMI_SVC_BM_WORDS          32u  /* 128 B = 32 x u32, 4 bits/u32 (wire ids 0..127) */
#define VENICE_WMI_SVC_EXT_WORDS         4u   /* 16 B = 4 x u32, 32 bits/u32 (wire ids 128..255) */
#define VENICE_WMI_SVC_EXT2_MAX_WORDS    24u  /* up to 768 ext2 bits (wire ids 256..1023) */
#define VENICE_WMI_TLV_SERVICE_AVAIL_FP  0x22fu /* save_ext_service_bitmap_tlv @ 0xee44c */

/* Exact Fig v2 host -> wire WMI service ID map (qca_cld3_fig_v2.ko:wmi_tlv_attach @ 0xfe688..0xfeeec). */
static inline uint32_t
venice_wmi_svc_host_to_wire(uint32_t host_id)
{
	switch (host_id) {
	case 185u: return 397u; /* Fig COEX multi, 0x488344 + 0xfea90..9c */
	case 85u:  return 70u;  /* 0x46  hw_mode 0xb->prio_pick */
	case 115u: return 99u;  /* 0x63  p+0xd8 (wma_rx_service_ready_event @ 0x3a9e24) */
	case 162u: return 176u; /* 0xb0  flag1 b19 NEW_HTT_MSG_FORMAT (0x3aaf48) */
	case 163u: return 182u; /* 0xb6  flag1 b20 PEER_UNMAP_CONF_SUPPORT (0x3aaf98) */
	case 182u: return 210u; /* 0xd2  flag1 b26 TX_COMPL_TSF64 (0x3aafe8) */
	case 244u: return 367u; /* 0x16f num_tdls_vdevs=2 (0x374f0) */
	case 246u: return 275u; /* 0x113 host_capab b3 (0x3ab088) */
	case 285u: return 343u; /* 0x157 feature_set_404d (wma_rx_ready_event @ 0x3abcc0) */
	case 303u: return 390u; /* 0x186 host_capab b14 (0x39674) */
	case 313u: return 479u; /* 0x1df host_capab b24 (0x3758c) */
	case 326u: return 420u; /* 0x1a4 mgmt_rx_srng */
	case 365u: return 498u; /* 0x1f2 host_svc b29 (0xef17c) */
	case 366u: return 488u; /* 0x1e8 host_capab b25 (0x375c0) */
	default:   return 0xffffu;
	}
}

struct venice_wmi_svc_state {
	bool sr_ok;
	uint16_t sr_len;
	uint16_t sr_bm_len;
	uint32_t sr_bm[VENICE_WMI_SVC_BM_WORDS];
	bool ext_ok;
	uint16_t svca_len;
	uint32_t ext_bm[VENICE_WMI_SVC_EXT_WORDS];
	uint32_t ext2_words;
	uint32_t ext2_bm[VENICE_WMI_SVC_EXT2_MAX_WORDS];
};

/* Check wire service bit per qca_cld3_fig_v2.ko:is_service_enabled_tlv @ 0xe3cbc..0xe3db8:
 *   wire   0..127: 4 bits/u32 in sr_bm[wire>>2]   >> (wire & 3)
 *   wire 128..255: 32 bits/u32 in ext_bm[(wire-128)>>5] >> (wire & 31)
 *   wire >= 256:   32 bits/u32 in ext2_bm[(wire-256)>>5] >> (wire & 31) */
static inline bool
venice_wmi_svc_wire_present(const struct venice_wmi_svc_state *st, uint32_t wire_id)
{
	if (!st || wire_id == 0xffffu) return false;
	if (wire_id < 128u) return st->sr_ok;
	if (wire_id < 256u) return st->ext_ok;
	return ((wire_id - 256u) >> 5) < st->ext2_words;
}

static inline bool
venice_wmi_svc_wire_enabled(const struct venice_wmi_svc_state *st, uint32_t wire_id)
{
	if (!venice_wmi_svc_wire_present(st, wire_id)) return false;
	if (wire_id < 128u) {
		return ((st->sr_bm[wire_id >> 2] >> (wire_id & 3u)) & 1u) != 0u;
	}
	if (wire_id < 256u) {
		return ((st->ext_bm[(wire_id - 128u) >> 5] >> (wire_id & 31u)) & 1u) != 0u;
	}
	return ((st->ext2_bm[(wire_id - 256u) >> 5] >> (wire_id & 31u)) & 1u) != 0u;
}

static inline bool
venice_wmi_svc_host_present(const struct venice_wmi_svc_state *st, uint32_t host_id)
{
	return venice_wmi_svc_wire_present(st, venice_wmi_svc_host_to_wire(host_id));
}

static inline bool
venice_wmi_svc_host_enabled(const struct venice_wmi_svc_state *st, uint32_t host_id)
{
	return venice_wmi_svc_wire_enabled(st, venice_wmi_svc_host_to_wire(host_id));
}

/* Pack 32 x 4-bit sr_bm[] words into 4 standard 32-bit bitmasks for compact logging. */
static inline void
venice_wmi_svc_pack_sr(const struct venice_wmi_svc_state *st, uint32_t out4[4])
{
	out4[0] = out4[1] = out4[2] = out4[3] = 0u;
	if (!st || !st->sr_ok) return;
	for (uint32_t wid = 0u; wid < 128u; wid++) {
		if (((st->sr_bm[wid >> 2] >> (wid & 3u)) & 1u) != 0u) {
			out4[wid >> 5] |= (1u << (wid & 31u));
		}
	}
}

/* Freestanding formatting helpers (no libc snprintf dependency). */
static inline char
venice_wmi_hex_ch(uint32_t n)
{
	return (char)((n < 10u) ? ('0' + n) : ('a' + (n - 10u)));
}

static inline uint16_t
venice_wmi_fmt_hex_slice(char *out, uint16_t out_cap,
    const uint8_t *buf, uint16_t len, uint16_t off, uint16_t chunk_max)
{
	if (!out || out_cap == 0u) return 0u;
	if (!buf || off >= len) {
		out[0] = '\0';
		return 0u;
	}
	uint16_t rem = (uint16_t)(len - off);
	uint16_t n = rem < chunk_max ? rem : chunk_max;
	uint16_t max_bytes = (uint16_t)((out_cap - 1u) / 2u);
	if (n > max_bytes) n = max_bytes;
	for (uint16_t i = 0u; i < n; i++) {
		uint8_t b = buf[off + i];
		out[i * 2u] = venice_wmi_hex_ch((uint32_t)(b >> 4));
		out[i * 2u + 1u] = venice_wmi_hex_ch((uint32_t)(b & 0xfu));
	}
	out[n * 2u] = '\0';
	return n;
}

static inline uint16_t
venice_wmi_fmt_u32_hex_list(char *out, uint16_t out_cap,
    const uint32_t *words, uint32_t count, char sep)
{
	if (!out || out_cap == 0u) return 0u;
	uint16_t p = 0u;
	if (!words || count == 0u) {
		if (out_cap >= 2u) { out[0] = '-'; out[1] = '\0'; return 1u; }
		out[0] = '\0';
		return 0u;
	}
	for (uint32_t i = 0u; i < count; i++) {
		uint16_t need = (uint16_t)((i > 0u ? 1u : 0u) + 8u);
		if ((uint32_t)(p + need + 1u) > (uint32_t)out_cap) break;
		if (i > 0u) out[p++] = sep;
		uint32_t v = words[i];
		for (int s = 28; s >= 0; s -= 4) {
			out[p++] = venice_wmi_hex_ch((v >> (uint32_t)s) & 0xfu);
		}
	}
	out[p] = '\0';
	return p;
}

static inline uint16_t
venice_wmi_fmt_u32_hex_compact(char *out, uint16_t out_cap,
    const uint32_t *words, uint32_t count, char sep)
{
	if (!out || out_cap == 0u) return 0u;
	uint16_t p = 0u;
	if (!words || count == 0u) {
		if (out_cap >= 2u) { out[0] = '-'; out[1] = '\0'; return 1u; }
		out[0] = '\0';
		return 0u;
	}
	for (uint32_t i = 0u; i < count; i++) {
		uint32_t v = words[i];
		char tmp[8];
		int start = 0;
		for (int k = 0; k < 8; k++) {
			tmp[k] = venice_wmi_hex_ch((v >> (uint32_t)((7 - k) * 4)) & 0xfu);
		}
		while (start < 7 && tmp[start] == '0') start++;
		uint16_t digits = (uint16_t)(8 - start);
		uint16_t need = (uint16_t)((i > 0u ? 1u : 0u) + digits);
		if ((uint32_t)(p + need + 1u) > (uint32_t)out_cap) break;
		if (i > 0u) out[p++] = sep;
		for (int k = start; k < 8; k++) out[p++] = tmp[k];
	}
	out[p] = '\0';
	return p;
}

static inline uint16_t
venice_wmi_fmt_svc_flags(char *out, uint16_t out_cap, const struct venice_wmi_svc_state *st)
{
	static const uint16_t ids[12] = {
		85u, 115u, 162u, 163u, 182u, 244u, 246u, 303u, 313u, 326u, 365u, 366u
	};
	if (!out || out_cap == 0u) return 0u;
	uint16_t p = 0u;
	for (uint32_t i = 0u; i < 12u; i++) {
		uint32_t id = ids[i];
		char d[4];
		uint32_t dl = 0u;
		if (id >= 100u) d[dl++] = (char)('0' + (id / 100u));
		if (id >= 10u) d[dl++] = (char)('0' + ((id / 10u) % 10u));
		d[dl++] = (char)('0' + (id % 10u));
		uint16_t need = (uint16_t)((i > 0u ? 1u : 0u) + dl + 2u);
		if ((uint32_t)(p + need + 1u) > (uint32_t)out_cap) break;
		if (i > 0u) out[p++] = ' ';
		for (uint32_t k = 0u; k < dl; k++) out[p++] = d[k];
		out[p++] = '=';
		if (!venice_wmi_svc_host_present(st, id)) {
			out[p++] = '?';
		} else {
			out[p++] = venice_wmi_svc_host_enabled(st, id) ? '1' : '0';
		}
	}
	out[p] = '\0';
	return p;
}

static inline uint16_t
venice_wmi_fmt_1d021_line(char *out, uint16_t out_cap, uint32_t rx,
    uint16_t rlen, uint16_t wmi_len, uint16_t off, const uint8_t *wmi)
{
	if (!out || out_cap < 64u) return 0u;
	static const char prefix[] = "VENICE-WIFI6-1D021: rx=";
	uint16_t p = 0u;
	uint16_t plen = (uint16_t)(sizeof(prefix) - 1u);
	memcpy(out, prefix, plen);
	p = plen;
	const uint32_t vals[4] = { rx, (uint32_t)rlen, (uint32_t)wmi_len, (uint32_t)off };
	const char *labels[4] = { " l=", " wlen=", " off=", " n=" };
	char hx[129];
	uint16_t n = venice_wmi_fmt_hex_slice(hx, (uint16_t)sizeof(hx), wmi, wmi_len, off, 64u);
	for (uint32_t i = 0u; i < 5u; i++) {
		uint32_t v = (i < 4u) ? vals[i] : (uint32_t)n;
		char dig[12];
		uint32_t dl = 0u;
		if (v == 0u) dig[dl++] = '0';
		else {
			char rev[12];
			uint32_t rl = 0u;
			while (v != 0u) { rev[rl++] = (char)('0' + (v % 10u)); v /= 10u; }
			while (rl > 0u) dig[dl++] = rev[--rl];
		}
		if ((uint32_t)(p + dl + 8u) >= (uint32_t)out_cap) break;
		memcpy(out + p, dig, dl);
		p = (uint16_t)(p + dl);
		if (i < 4u) {
			uint16_t ll = (uint16_t)strlen(labels[i]);
			memcpy(out + p, labels[i], ll);
			p = (uint16_t)(p + ll);
		}
	}
	static const char htag[] = " hex=";
	uint16_t htlen = (uint16_t)(sizeof(htag) - 1u);
	uint16_t hxlen = (uint16_t)strlen(hx);
	if ((uint32_t)(p + htlen + hxlen + 1u) <= (uint32_t)out_cap) {
		memcpy(out + p, htag, htlen);
		p = (uint16_t)(p + htlen);
		memcpy(out + p, hx, hxlen);
		p = (uint16_t)(p + hxlen);
	}
	out[p] = '\0';
	return p;
}

#define VENICE_WMI_TLV_ARRAY_UINT32      0x10u
#define VENICE_WMI_TLV_ARRAY_BYTE        0x11u
#define VENICE_WMI_TLV_ARRAY_STRUC       0x12u
#define VENICE_WMI_TLV_ARRAY_FIXED       0x13u
#define VENICE_WMI_TLV_SVC_READY_FP      0x20u
#define VENICE_WMI_TLV_CHAN_INFO         0x26u
#define VENICE_WMI_TLV_INIT_FP           0x4au
#define VENICE_WMI_TLV_RESOURCE_CFG      0x4bu
#define VENICE_WMI_TLV_MEM_CHUNK         0x4cu
#define VENICE_WMI_TLV_START_SCAN_FP     0x4du
#define VENICE_WMI_TLV_STOP_SCAN_FP      0x4eu
#define VENICE_WMI_TLV_SCAN_CHAN_LIST_FP 0x4fu
#define VENICE_WMI_TLV_CHANNEL           0x50u
#define VENICE_WMI_TLV_PDEV_SET_REGDOMAIN 0x51u
#define VENICE_WMI_TLV_PDEV_SET_PARAM    0x52u
#define VENICE_WMI_TLV_VDEV_CREATE_FP    0x56u
#define VENICE_WMI_TLV_VDEV_DELETE_FP    0x57u
#define VENICE_WMI_TLV_VDEV_SET_PARAM    0x5fu
#define VENICE_WMI_TLV_PEER_CREATE_FP    0x61u
#define VENICE_WMI_TLV_PEER_DELETE_FP    0x62u
#define VENICE_WMI_TLV_STA_PS_MODE       0x6cu
#define VENICE_WMI_TLV_REQUEST_STATS_CMD 0x8fu  /* verified 5-anchor span 0x52..0xac */
#define VENICE_WMI_TLV_PDEV_SET_BASE_MACADDR 0xacu
#define VENICE_WMI_TLV_PDEV_GET_TEMP_CMD 0xeau  /* ath12k/wmi.h: 0xac + 62 */
#define VENICE_WMI_TLV_PDEV_TEMP_EVT     0xebu  /* ath12k/wmi.h: 0xea + 1 */
#define VENICE_WMI_TLV_MODEM_POWER_STATE 0x105u
#define VENICE_WMI_TLV_SET_CURRENT_COUNTRY 0x25fu /* send_set_country_cmd_tlv @ 0xf6548 */
#define VENICE_WMI_TLV_VDEV_STREAMS      0x19bu
#define VENICE_WMI_TLV_LOG_SUPPORTED     0x18du
#define VENICE_WMI_TLV_HW_MODE_CFG       0x203u
#define VENICE_WMI_TLV_DUAL_MAC_CONFIG   0x204u /* send_pdev_set_dual_mac_config_cmd_tlv @ 0x645760 */
#define VENICE_WMI_TLV_ANTENNA_MODE      0x205u
#define VENICE_WMI_TLV_HW_MODE_RESP      0x206u
#define VENICE_WMI_TLV_COEX_CONFIG       0x20au /* send_coex_config_cmd_tlv @ 0x0efc78 */
#define VENICE_WMI_TLV_MAC_PHY_CAPS      0x210u
#define VENICE_WMI_TLV_HW_MODE_CAPS      0x211u
#define VENICE_WMI_TLV_SREX_T212         0x212u /* extract_service_ready_ext_tlv @ 0xf2a14 (psoc_info+0x340/+0x348) */
#define VENICE_WMI_TLV_SREX_T214         0x214u /* extract_service_ready_ext_tlv @ 0xf2a2c (psoc_info+0x344) */
#define VENICE_WMI_TLV_BAND_TO_MAC       0x24bu /* init_cmd_send_tlv @ 0xef380 */
#define VENICE_WMI_TLV_VDEV_NSS_CHAIN_PARAMS 0x2fbu /* send_vdev_nss_chain_params_cmd_tlv @ 0x0e4254 */
#define VENICE_WMI_TLV_ELNA_BYPASS       0x337u /* send_set_elna_bypass_cmd_tlv @ 0x6170cc */
#define VENICE_WMI_TLV_PEER_CREATE_CONF  0x364u
#define VENICE_WMI_TLV_PEER_MLO_FLAGS    0x3d5u
#define VENICE_WMI_TLV_FEATURE_SET_FP    0x456u /* feature_set_cmd_send_tlv @ 0x0fbaac */
#define VENICE_WMI_TLV_COEX_MULTI_CONFIG 0x4c7u /* send_coex_multi_config_cmd_tlv @ 0x0ef7a4 */
#define VENICE_WMI_TLV_VDEV_CREATE_4E7   0x4e7u /* send_vdev_create_cmd_tlv @ 0xe4068 */

#define VENICE_WMI_SCAN_CHAN_LIST_FLAG_APPEND      0x01u /* seg15 @ 0x1a678a8 */
#define VENICE_WMI_SCAN_CHAN_LIST_FLAG_FORCE_RESET 0x02u /* send_scan_chan_list_cmd_tlv @ 0xe7ed8 */
#define VENICE_WMI_HW_MODE_DBS_OR_SBS              5u    /* SREX hw_mode_caps[0] on Fig v2 */
#define VENICE_WMI_HW_MODE_MAX                     0xbu  /* init_cmd_send_tlv @ 0xef36c */

/* Exact Fig v2 host ABI version (qca_cld3_fig_v2.ko:init_cmd_send_tlv @ 0xef4b4..0xef4e8) */
#define VENICE_WMI_HOST_ABI_VER0         0x01000000u
#define VENICE_WMI_HOST_ABI_VER1         0x00000701u
#define VENICE_WMI_HOST_ABI_NS0          0x5f414351u /* "QCA_" */
#define VENICE_WMI_HOST_ABI_NS1          0x00004c4du /* "ML\0\0" */

#define VENICE_WMI_VDEV_TYPE_STA         2u
#define VENICE_WMI_SCAN_FLAG_PASSIVE     0x01u
#define VENICE_WMI_SCAN_FLAG_BCAST_PROBE 0x02u
#define VENICE_WMI_SCAN_FLAG_CCK_RATES   0x04u
#define VENICE_WMI_SCAN_FLAG_OFDM_RATES  0x08u
#define VENICE_WMI_SCAN_FLAG_CHAN_STAT   0x10u
#define VENICE_WMI_SCAN_FLAG_DS_IE       0x20u
#define VENICE_WMI_SCAN_FLAG_ACTIVE_STOCK \
	(VENICE_WMI_SCAN_FLAG_BCAST_PROBE | VENICE_WMI_SCAN_FLAG_CCK_RATES | \
	 VENICE_WMI_SCAN_FLAG_OFDM_RATES | VENICE_WMI_SCAN_FLAG_DS_IE) /* 0x2e */
#define VENICE_WMI_SCAN_STOP_ONE         1u
#define VENICE_WMI_SCAN_STOP_VDEV_ALL    2u
#define VENICE_WMI_SCAN_STOP_ALL         3u
#define VENICE_WMI_CHAN_INFO_ALLOW_HT    0x00000800u
#define VENICE_WMI_CHAN_INFO_ALLOW_VHT   0x00001000u
#define VENICE_WMI_HOST_SCAN_ID_PREFIX   0xa000u
#define VENICE_WMI_SCAN_EVT_STARTED      0x01u
#define VENICE_WMI_SCAN_EVT_COMPLETED    0x02u
#define VENICE_WMI_SCAN_EVT_START_FAIL   0x40u

#define VENICE_WMI_MAX_MEM_REQS          8u
#define VENICE_WMI_MAX_SCAN_CHANS        16u
#define VENICE_WMI_MAX_APS               16u
#define VENICE_FIG_WMI_MEM_IOVA_BASE     0x92100000ULL
#define VENICE_FIG_WMI_MEM_IOVA_LIMIT    0x93f00000ULL

/* Little-endian helpers (strictly self-contained for host & kernel builds) */
static inline uint16_t venice_wmi_r16(const uint8_t *p)
{
	return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}

static inline uint32_t venice_wmi_r32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void venice_wmi_w16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static inline void venice_wmi_w32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline void venice_wmi_tlv_hdr(uint8_t *p, uint16_t tag, uint16_t len)
{
	venice_wmi_w16(p, len);
	venice_wmi_w16(p + 2u, tag);
}

static inline uint16_t venice_wmi_align4(uint16_t n)
{
	return (uint16_t)((n + 3u) & ~3u);
}

#include "venice_fig_rxid.h"

/* Parse WMI_SERVICE_READY_EVENTID (0x0001) wmi_service_bitmap (TLV [4] ARRAY_UINT32, 128 B). */
static inline bool
venice_wmi_parse_service_ready_bitmap(const uint8_t *wmi, uint16_t wmi_len,
    struct venice_wmi_svc_state *st)
{
	if (!wmi || !st || wmi_len < 12u) return false;
	if (venice_wmi_r32(wmi) != VENICE_WMI_EVT_SERVICE_READY) return false;
	st->sr_len = wmi_len;
	uint16_t pos = 4u;
	bool found = false;
	while ((uint32_t)(pos + 4u) <= (uint32_t)wmi_len) {
		uint16_t tlen = venice_wmi_r16(wmi + pos);
		uint16_t ttag = venice_wmi_r16(wmi + pos + 2u);
		uint16_t step = (uint16_t)(4u + venice_wmi_align4(tlen));
		if ((uint32_t)(pos + 4u + tlen) > (uint32_t)wmi_len) break;
		if (ttag == VENICE_WMI_TLV_ARRAY_UINT32 && tlen >= 128u) {
			for (uint32_t i = 0u; i < VENICE_WMI_SVC_BM_WORDS; i++) {
				st->sr_bm[i] = venice_wmi_r32(wmi + pos + 4u + i * 4u);
			}
			st->sr_bm_len = tlen;
			st->sr_ok = true;
			found = true;
		}
		if (step == 0u) break;
		pos = (uint16_t)(pos + step);
	}
	return found;
}

/* Parse WMI_SERVICE_AVAILABLE_EVENTID (0x0003) ext (fp+0x08..0x17) + ext2 ARRAY_UINT32. */
static inline bool
venice_wmi_parse_service_avail(const uint8_t *wmi, uint16_t wmi_len,
    struct venice_wmi_svc_state *st)
{
	if (!wmi || !st || wmi_len < 12u) return false;
	if (venice_wmi_r32(wmi) != VENICE_WMI_EVT_SERVICE_AVAIL) return false;
	st->svca_len = wmi_len;
	st->ext_ok = false;
	st->ext2_words = 0u;
	memset(st->ext_bm, 0, sizeof(st->ext_bm));
	memset(st->ext2_bm, 0, sizeof(st->ext2_bm));
	uint16_t pos = 4u;
	while ((uint32_t)(pos + 4u) <= (uint32_t)wmi_len) {
		uint16_t tlen = venice_wmi_r16(wmi + pos);
		uint16_t ttag = venice_wmi_r16(wmi + pos + 2u);
		uint16_t step = (uint16_t)(4u + venice_wmi_align4(tlen));
		if ((uint32_t)(pos + 4u + tlen) > (uint32_t)wmi_len) break;
		if (ttag == VENICE_WMI_TLV_SERVICE_AVAIL_FP && tlen >= 0x14u) {
			for (uint32_t i = 0u; i < VENICE_WMI_SVC_EXT_WORDS; i++) {
				st->ext_bm[i] = venice_wmi_r32(wmi + pos + 8u + i * 4u);
			}
			st->ext_ok = true;
		} else if (ttag == VENICE_WMI_TLV_ARRAY_UINT32) {
			uint32_t nw = (uint32_t)(tlen / 4u);
			if (nw > VENICE_WMI_SVC_EXT2_MAX_WORDS) nw = VENICE_WMI_SVC_EXT2_MAX_WORDS;
			for (uint32_t i = 0u; i < nw; i++) {
				st->ext2_bm[i] = venice_wmi_r32(wmi + pos + 4u + i * 4u);
			}
			st->ext2_words = nw;
		}
		if (step == 0u) break;
		pos = (uint16_t)(pos + step);
	}
	return st->ext_ok || st->ext2_words > 0u;
}

static inline uint16_t venice_wmi_wrap_htc(uint8_t *out, uint8_t ep, uint32_t cmd_id, uint16_t tlv_len)
{
	uint16_t plen = (uint16_t)(4u + tlv_len);
	out[0] = ep;
	out[1] = 0u;
	venice_wmi_w16(out + 2u, plen);
	out[4] = 0u;
	out[5] = 0u;
	out[6] = 0u;
	out[7] = 0u;
	venice_wmi_w32(out + 8u, cmd_id);
	return (uint16_t)(8u + plen);
}

/* Parse HTC RX trailer for credit replenishments (HTC_RECORD_CREDITS = 1).
 * Exact stock wire layout (qca_cld3_fig_v2.ko:htc_rx_completion_handler @ 0x10000..0x10018
 * and htc_process_credit_rpt @ 0x13cf4..0x13d34):
 *   record header: le32 (rec_id = hdr & 0xff, rec_len = (hdr >> 8) & 0xff)
 *   credit entry:  le32 (ep = e & 0xff, credits = (e >> 8) & 0xff), count = rec_len / 4 */
static inline uint16_t
venice_htc_parse_credits(const uint8_t *frame, uint16_t copy_len, uint8_t *ep_credits, uint8_t max_ep)
{
	if (!frame || copy_len < 8u || !(frame[1] & VENICE_HTC_FLAG_RECV_TRAILER)) {
		return 0u;
	}
	uint16_t plen = venice_wmi_r16(frame + 2u);
	uint8_t tlen = frame[4];
	if (tlen < 4u || tlen > plen || (uint32_t)(8u + plen) > (uint32_t)copy_len) {
		return 0u;
	}
	const uint8_t *tr = frame + 8u + plen - tlen;
	uint16_t off = 0u;
	uint16_t added = 0u;
	while ((uint32_t)(off + 4u) <= (uint32_t)tlen) {
		uint32_t hdr = venice_wmi_r32(tr + off);
		uint8_t rec_id = (uint8_t)(hdr & 0xffu);
		uint8_t rec_len = (uint8_t)((hdr >> 8) & 0xffu);
		off = (uint16_t)(off + 4u);
		if ((uint32_t)(off + rec_len) > (uint32_t)tlen) {
			break;
		}
		if (rec_id == VENICE_HTC_RECORD_CREDITS) {
			for (uint16_t i = 0u; (uint32_t)(i + 4u) <= (uint32_t)rec_len; i = (uint16_t)(i + 4u)) {
				uint32_t ent = venice_wmi_r32(tr + off + i);
				uint8_t rep = (uint8_t)(ent & 0xffu);
				uint8_t rcred = (uint8_t)((ent >> 8) & 0xffu);
				if (rep < max_ep) {
					uint16_t nv = (uint16_t)ep_credits[rep] + (uint16_t)rcred;
					ep_credits[rep] = nv > 255u ? 255u : (uint8_t)nv;
				}
				added = (uint16_t)(added + rcred);
			}
		}
		off = (uint16_t)(off + rec_len);
	}
	return added;
}

struct venice_wmi_mem_req {
	uint32_t req_id;
	uint32_t unit_size;
	uint32_t req_flags;
	uint32_t num_units;
};

struct venice_wmi_service_ready {
	bool valid;
	uint32_t sw_ver;
	uint32_t abi_ver;
	uint32_t phy_cap;
	uint32_t max_frag;
	uint32_t ht_cap;
	uint32_t vht_cap;
	uint32_t num_mem_reqs;
	struct venice_wmi_mem_req reqs[VENICE_WMI_MAX_MEM_REQS];
};

static inline bool
venice_wmi_parse_service_ready(const uint8_t *wmi, uint16_t wmi_len, struct venice_wmi_service_ready *out)
{
	memset(out, 0, sizeof(*out));
	if (!wmi || wmi_len < 4u + 4u + 0x50u) return false;
	if (venice_wmi_r32(wmi) != VENICE_WMI_EVT_SERVICE_READY) return false;

	uint16_t pos = 4u;
	uint16_t fp_len = venice_wmi_r16(wmi + pos);
	uint16_t fp_tag = venice_wmi_r16(wmi + pos + 2u);
	if (fp_tag != VENICE_WMI_TLV_SVC_READY_FP || fp_len < 0x50u ||
	    (uint32_t)(pos + 4u + fp_len) > (uint32_t)wmi_len) {
		return false;
	}
	const uint8_t *fp = wmi + pos;
	out->sw_ver = venice_wmi_r32(fp + 0x04u);
	out->abi_ver = venice_wmi_r32(fp + 0x08u);
	out->phy_cap = venice_wmi_r32(fp + 0x20u);
	out->ht_cap = venice_wmi_r32(fp + 0x28u);
	out->vht_cap = venice_wmi_r32(fp + 0x2cu);
	out->num_mem_reqs = venice_wmi_r32(fp + 0x4cu);
	if (fp_len >= 0x54u) out->max_frag = venice_wmi_r32(fp + 0x50u); /* extract_service_ready_tlv @ 0xee604 */
	out->valid = true;

	pos = (uint16_t)(pos + 4u + venice_wmi_align4(fp_len));
	if (out->num_mem_reqs == 0u) return true;

	/* Scan following TLVs for the ARRAY_STRUC holding mem_req entries (20 B each). */
	while ((uint32_t)(pos + 4u) <= (uint32_t)wmi_len) {
		uint16_t tlen = venice_wmi_r16(wmi + pos);
		uint16_t ttag = venice_wmi_r16(wmi + pos + 2u);
		uint16_t step = (uint16_t)(4u + venice_wmi_align4(tlen));
		if ((uint32_t)(pos + 4u + tlen) > (uint32_t)wmi_len) break;
		if (ttag == VENICE_WMI_TLV_ARRAY_STRUC && tlen >= out->num_mem_reqs * 20u) {
			const uint8_t *e = wmi + pos + 4u;
			uint32_t n = out->num_mem_reqs <= VENICE_WMI_MAX_MEM_REQS
			    ? out->num_mem_reqs : VENICE_WMI_MAX_MEM_REQS;
			for (uint32_t i = 0u; i < n; i++) {
				const uint8_t *rec = e + i * 20u;
				out->reqs[i].req_id = venice_wmi_r32(rec + 0x04u);
				out->reqs[i].unit_size = venice_wmi_r32(rec + 0x08u);
				out->reqs[i].req_flags = venice_wmi_r32(rec + 0x0cu);
				out->reqs[i].num_units = venice_wmi_r32(rec + 0x10u);
			}
			break;
		}
		if (step == 0u) break;
		pos = (uint16_t)(pos + step);
	}
	return true;
}

struct venice_wmi_mem_chunk {
	uint32_t req_id;
	uint64_t iova;
	uint32_t size;
};

/* Pack WMI_INIT_CMDID (0x0001) wrapped in 8 B HTC header (ep=1).
 * Byte-exact match to qca_cld3_fig_v2.ko:
 *   - init_deinit_prepare_send_init_cmd (0x37284..0x372a0): cfg_hw_mode_id==0 -> 0xb (WMI_HW_MODE_MAX)
 *   - init_cmd_send_tlv (0xee9bc..0xef568):
 *       when hw_mode_id==0xb, omits BOTH hw_mode_config (0x203) AND band_to_mac (0x12)
 *       tlv_len = 32 (INIT_FP) + 352 (RESOURCE_CFG) + 4 (MEM_ARR hdr) + n*20 (0x184 + n*20)
 *   - unconditional RESOURCE_CFG writes in init_cmd_send_tlv:
 *       +0xb0  (x28+0xd0)  |= 0x00040000 (eed6c)
 *       +0x110 (x28+0x130) |= 0x00800000 (ef0e0..ef0fc)
 *       +0x114 (x28+0x134) |= 0x00000022 (eeec0 | eef6c)
 *       +0x118 (x28+0x138)  = 0x00000010 (eebf8) */
/* Stock init_cmd_send_tlv (0xeec88..0xef1d4) resource_config flags:
 *   - FLAG1_STOCK_V2 adds bit 9 (0x200, wma_set_default_tgt_config @ 0x3a704c -> 0xef0a4)
 *     and bit 30 (0x40000000, non-IPA mode @ 0x3a7110 -> 0xeed90)
 *   - HOST_SVC_V2 adds bit 29 (0x20000000, init_cmd_send_tlv @ 0xef17c wmi_service_enabled(365)==1) */
#define VENICE_WMI_RSRC_FLAG1_BASE      0x00040000u
#define VENICE_WMI_RSRC_FLAG1_STRAY     0x0400d000u /* 0x1000|0xc000|0x4000000 (stray in v135) */
#define VENICE_WMI_RSRC_FLAG1_STOCK     0x041cd400u /* 0x400|0x1000|0xc000|0x40000|0x80000|0x100000|0x4000000 */
#define VENICE_WMI_RSRC_FLAG1_STOCK_V2  0x441cd600u /* FLAG1_STOCK | 0x200 | 0x40000000 */
#define VENICE_WMI_RSRC_FLAG1_RETAIL    0x401c0600u /* FLAG1_STOCK_V2 & ~STRAY (wma_set_default_tgt_config) */
#define VENICE_WMI_RSRC_HOST_SVC_BASE   0x00800000u
#define VENICE_WMI_RSRC_HOST_SVC_V2     0x20800000u /* bit 23 | bit 29 (svc 365) */
#define VENICE_WMI_RSRC_HOST_CAP_BASE   0x00000022u /* bit 1 | bit 5 (eeec0, eef6c) */

/* Opt-in wifi_wmi_cfg2 bits 14..21 (default OFF; bits 0..13 untouched). */
#define VENICE_WMI_CFG2_INIT_RETAIL_FLAG1  (1u << 14) /* 0x004000 */
#define VENICE_WMI_CFG2_INIT_RETAIL_COUNTS (1u << 15) /* 0x008000 */
#define VENICE_WMI_CFG2_INIT_CHAINMASK7    (1u << 16) /* 0x010000 */
#define VENICE_WMI_CFG2_INIT_OPT_PWR       (1u << 17) /* 0x020000 */
#define VENICE_WMI_CFG2_INIT_FLAG1_B31     (1u << 18) /* 0x040000 */
#define VENICE_WMI_CFG2_INIT_HCAP_SMEM     (1u << 19) /* 0x080000 */
#define VENICE_WMI_CFG2_INIT_SREX_WIRE     (1u << 20) /* 0x100000 */
#define VENICE_WMI_CFG2_INIT_EPM           (1u << 21) /* 0x200000 */
/* Opt-in v137 wifi_wmi_cfg2 bits 22..26 (default OFF; bits 0..21 untouched). */
#define VENICE_WMI_CFG2_INIT_SREX_P344_P350 (1u << 22) /* 0x0400000 */
#define VENICE_WMI_CFG2_FWOL_ILP_HW_ASSIST  (1u << 23) /* 0x0800000 */
#define VENICE_WMI_CFG2_PRE_ENABLE_PARAMS   (1u << 24) /* 0x1000000 */
#define VENICE_WMI_CFG2_FEATURE_SET_404D    (1u << 25) /* 0x2000000 */
#define VENICE_WMI_CFG2_HM5_DISJOINT        (1u << 26) /* 0x4000000 */
/* Opt-in v138 wifi_wmi_cfg2 bits 27..30 (default OFF; bits 0..26 untouched, <= 0x7fffffff). */
#define VENICE_WMI_CFG2_INIT_NUM_VDEVS5     (1u << 27) /* 0x08000000 gNumVdevs=5 (peers=8,tids=16) */
#define VENICE_WMI_CFG2_INIT_HOST_SVC_SUSP  (1u << 28) /* 0x10000000 host_svc |= 0xc0 (sap/go bus susp) */
#define VENICE_WMI_CFG2_REDUCE_PWR_SCAN     (1u << 29) /* 0x20000000 PDEV 0xf3=1 (enable_reduce_pwr_scan) */
#define VENICE_WMI_CFG2_INIT_HOST_SVC_B25   (1u << 30) /* 0x40000000 host_svc |= 0x02000000 (0xef160) */

struct venice_wmi_init_v136_opts {
	bool retail_flag1;   /* bit14: strip stray 0x1000|0xc000|0x4000000 (0x401c0600 when f2=1) */
	bool retail_counts;  /* bit15: num_peers=vdevs+3, num_tids=(vdevs+1)*2+4, max_frag=2, p+0xdc=7, p+0x154=1 */
	bool chainmask7;     /* bit16: tx/rx_chain_mask=0x7 */
	bool opt_pwr;        /* bit17: host_svc b24 (0x1000000) instead of b23 (0x800000) */
	bool flag1_b31;      /* bit18: flag1 |= 0x80000000 (g_enable_pci_gen) */
	bool hcap_smem;      /* bit19: host_capab |= 0x8000 (gEnableSmemMailbox) */
	bool srex_wire;      /* bit20: gate svc-dependent bits from live SR+SVCA bitmaps */
	bool epm;            /* bit21: host_svc |= 0x100000 (epm_enable) */
	bool srex_p344_p350; /* bit22: write srex.psoc_344->p+0xec, max_bssid_rx_filters->p+0x100 */
	bool num_vdevs5;     /* bit27: gNumVdevs=5 (p+0x04=5, peers=8, tids=16 when retail_counts) */
	bool host_svc_susp;  /* bit28: host_svc |= 0x40 | 0x80 (enable_bus_suspend_in_sap/go_mode) */
	bool host_svc_b25;   /* bit30: host_svc |= 0x02000000 (init_cmd_send_tlv @ 0xef160) */
	bool has_srex_p344;
	uint32_t srex_p344;
	uint32_t srex_p350;
	const struct venice_wmi_svc_state *svc; /* live SR+SVCA bitmaps for bit20 */
};

static inline void
venice_wmi_init_v137_attach_srex(struct venice_wmi_init_v136_opts *out,
    uint32_t psoc_344, bool has_t214, uint32_t max_bssid_rx_filters)
{
	if (!out) return;
	out->has_srex_p344 = has_t214;
	out->srex_p344 = psoc_344;
	out->srex_p350 = max_bssid_rx_filters;
}

static inline void
venice_wmi_init_v136_from_cfg2(uint32_t cfg2, const struct venice_wmi_svc_state *svc,
    struct venice_wmi_init_v136_opts *out)
{
	memset(out, 0, sizeof(*out));
	out->retail_flag1 = (cfg2 & VENICE_WMI_CFG2_INIT_RETAIL_FLAG1) != 0u;
	out->retail_counts = (cfg2 & VENICE_WMI_CFG2_INIT_RETAIL_COUNTS) != 0u;
	out->chainmask7 = (cfg2 & VENICE_WMI_CFG2_INIT_CHAINMASK7) != 0u;
	out->opt_pwr = (cfg2 & VENICE_WMI_CFG2_INIT_OPT_PWR) != 0u;
	out->flag1_b31 = (cfg2 & VENICE_WMI_CFG2_INIT_FLAG1_B31) != 0u;
	out->hcap_smem = (cfg2 & VENICE_WMI_CFG2_INIT_HCAP_SMEM) != 0u;
	out->srex_wire = (cfg2 & VENICE_WMI_CFG2_INIT_SREX_WIRE) != 0u;
	out->epm = (cfg2 & VENICE_WMI_CFG2_INIT_EPM) != 0u;
	out->srex_p344_p350 = (cfg2 & VENICE_WMI_CFG2_INIT_SREX_P344_P350) != 0u;
	out->num_vdevs5 = (cfg2 & VENICE_WMI_CFG2_INIT_NUM_VDEVS5) != 0u;
	out->host_svc_susp = (cfg2 & VENICE_WMI_CFG2_INIT_HOST_SVC_SUSP) != 0u;
	out->host_svc_b25 = (cfg2 & VENICE_WMI_CFG2_INIT_HOST_SVC_B25) != 0u;
	out->svc = svc;
}

static inline void
venice_wmi_init_flag_words(bool stock_flags_v2, bool extra_flags,
    uint32_t *out_flag1, uint32_t *out_host_svc)
{
	if (out_flag1) {
		*out_flag1 = stock_flags_v2 ? VENICE_WMI_RSRC_FLAG1_STOCK_V2 :
		    (extra_flags ? VENICE_WMI_RSRC_FLAG1_STOCK : VENICE_WMI_RSRC_FLAG1_BASE);
	}
	if (out_host_svc) {
		*out_host_svc = stock_flags_v2 ? VENICE_WMI_RSRC_HOST_SVC_V2 :
		    VENICE_WMI_RSRC_HOST_SVC_BASE;
	}
}

static inline uint32_t
venice_wmi_ani_pdev_id(uint8_t step, bool per_pdev)
{
	if (!per_pdev || step == 0u) return 0u;
	return step == 1u ? 1u : 2u;
}

struct venice_wmi_band_to_mac {
	uint32_t pdev_id;    /* target pdev_id (1 = 1st MAC, 2 = 2nd MAC) */
	uint32_t start_freq; /* MHz */
	uint32_t end_freq;   /* MHz */
};

struct venice_wmi_init_hw_mode {
	uint32_t hw_mode_id; /* 5 = WMI_HOST_HW_MODE_DBS_OR_SBS; 0xb omits TLVs */
	uint32_t num_band_to_mac;
	struct venice_wmi_band_to_mac b2m[4];
};

static inline uint16_t
venice_wmi_pack_init_cmd_v5(uint8_t *out, uint16_t out_cap, uint8_t ep,
    const struct venice_wmi_mem_chunk *chunks, uint32_t num_chunks,
    bool extra_flags, const struct venice_wmi_init_hw_mode *hm, bool stock_flags_v2,
    bool init_res_ext, bool init_res_ext2,
    const struct venice_wmi_init_v136_opts *v136)
{
	bool emit_hm = (hm != NULL && hm->hw_mode_id != VENICE_WMI_HW_MODE_MAX);
	uint32_t nb2m = emit_hm ? hm->num_band_to_mac : 0u;
	if (nb2m > 4u) nb2m = 4u;
	uint16_t chunks_bytes = (uint16_t)(num_chunks * 20u);
	uint16_t hm_bytes = emit_hm ? (uint16_t)(16u + 4u + nb2m * 16u) : 0u;
	uint16_t tlv_len = (uint16_t)(32u + 352u + 4u + chunks_bytes + hm_bytes);
	uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || num_chunks > VENICE_WMI_MAX_MEM_REQS || total_bytes > out_cap) return 0u;

	bool v136_fl1 = v136 && v136->retail_flag1;
	bool v136_cnt = v136 && v136->retail_counts;
	bool v136_cm7 = v136 && v136->chainmask7;
	bool v136_opt = v136 && v136->opt_pwr;
	bool v136_b31 = v136 && v136->flag1_b31;
	bool v136_smem = v136 && v136->hcap_smem;
	bool v136_srex = v136 && v136->srex_wire;
	bool v136_epm = v136 && v136->epm;
	bool v138_nv5 = v136 && v136->num_vdevs5;
	bool v138_susp = v136 && v136->host_svc_susp;
	bool v138_b25 = v136 && v136->host_svc_b25;
	uint32_t n_vdevs = v138_nv5 ? 5u : 4u;
	const struct venice_wmi_svc_state *svc = v136 ? v136->svc : NULL;

	memset(out, 0, total_bytes);
	uint8_t *p = out + 12u;

	/* fixed_param (tag=0x4a, len=0x1c = 28 B) */
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_INIT_FP, 0x1cu);
	venice_wmi_w32(p + 0x04u, VENICE_WMI_HOST_ABI_VER0); /* sw_ver */
	venice_wmi_w32(p + 0x08u, VENICE_WMI_HOST_ABI_VER1); /* abi_ver */
	venice_wmi_w32(p + 0x0cu, VENICE_WMI_HOST_ABI_NS0);  /* "QCA_" */
	venice_wmi_w32(p + 0x10u, VENICE_WMI_HOST_ABI_NS1);  /* "ML\0\0" */
	venice_wmi_w32(p + 0x1cu, num_chunks);               /* num_host_mem_chunks */
	p += 32u;

	/* wmi_resource_config (tag=0x4b, len=0x15c = 348 B) */
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_RESOURCE_CFG, 0x15cu);
	venice_wmi_w32(p + 0x04u, n_vdevs); /* num_vdevs (gNumVdevs=5 in retail fig_v2 INI) */
	venice_wmi_w32(p + 0x08u, v136_cnt ? (n_vdevs + 3u) : 16u); /* num_peers (3a6f04) */
	venice_wmi_w32(p + 0x0cu, init_res_ext2 ? 1u : 0u); /* num_offload_peers (3a6f2c: >=1) */
	venice_wmi_w32(p + 0x10u, init_res_ext2 ? 1u : 0u); /* num_offload_reorder_buffs (3a6f80: >=1) */
	venice_wmi_w32(p + 0x14u, 2u);    /* num_peer_keys */
	venice_wmi_w32(p + 0x18u, v136_cnt ? ((n_vdevs + 1u) * 2u + 4u) : 32u); /* num_tids (3a6f00) */
	venice_wmi_w32(p + 0x1cu, 16u);   /* ast_skid_limit */
	venice_wmi_w32(p + 0x20u, v136_cm7 ? 7u : 3u);    /* tx_chain_mask (3a6f1c: 0x7) */
	venice_wmi_w32(p + 0x24u, v136_cm7 ? 7u : 3u);    /* rx_chain_mask (3a6f34: 0x7) */
	venice_wmi_w32(p + 0x28u, 100u);  /* rx_timeout_pri[0] */
	venice_wmi_w32(p + 0x2cu, 100u);  /* rx_timeout_pri[1] */
	venice_wmi_w32(p + 0x30u, 100u);  /* rx_timeout_pri[2] */
	venice_wmi_w32(p + 0x34u, 40u);   /* rx_timeout_pri[3] */
	venice_wmi_w32(p + 0x38u, 2u);    /* rx_decap_mode (Ethernet) */
	venice_wmi_w32(p + 0x3cu, 8u);    /* scan_max_pending_req */
	venice_wmi_w32(p + 0x40u, 4u);    /* bmiss_offload_max_vdev */
	venice_wmi_w32(p + 0x44u, 3u);    /* roam_offload_max_vdev */
	venice_wmi_w32(p + 0x48u, 8u);    /* roam_offload_max_ap_profiles */
	venice_wmi_w32(p + 0x58u, 1024u); /* tx_dbg_log_size */
	venice_wmi_w32(p + 0x70u, 3u);    /* gtk_offload_max_vdev */
	venice_wmi_w32(p + 0x74u, 1056u); /* num_msdu_desc (0x420) */
	venice_wmi_w32(p + 0x78u, v136_cnt ? 2u : 10u);   /* max_frag_entries (3aa568: <=2) */
	uint32_t tdls_vdevs = 1u;
	if (v136_srex && venice_wmi_svc_host_present(svc, 244u)) {
		tdls_vdevs = venice_wmi_svc_host_enabled(svc, 244u) ? 2u : 1u; /* 374f0 */
	}
	venice_wmi_w32(p + 0x7cu, tdls_vdevs);            /* num_tdls_vdevs */
	venice_wmi_w32(p + 0x80u, 8u);    /* num_tdls_conn_table_entries */
	venice_wmi_w32(p + 0x84u, 3u);    /* beacon_tx_offload_max_vdev */
	venice_wmi_w32(p + 0x88u, 32u);   /* num_multicast_filter_entries */
	venice_wmi_w32(p + 0x90u, 6u);    /* num_keep_alive_pattern */
	venice_wmi_w32(p + 0x98u, 1u);    /* max_tdls_concurrent_sleep_sta */
	venice_wmi_w32(p + 0x9cu, 1u);    /* max_tdls_concurrent_buffer_sta */
	venice_wmi_w32(p + 0xa4u, 1u);    /* num_ocb_vdevs */
	venice_wmi_w32(p + 0xa8u, 2u);    /* num_ocb_channels */
	venice_wmi_w32(p + 0xacu, 2u);    /* num_ocb_schedules */
	uint32_t flag1_val = 0u, host_svc_val = 0u;
	uint32_t host_cap_val = VENICE_WMI_RSRC_HOST_CAP_BASE;
	venice_wmi_init_flag_words(stock_flags_v2, extra_flags, &flag1_val, &host_svc_val);
	/* Verified against qca_cld3_fig_v2.ko:wma_set_default_tgt_config (0x3a6e88..0x3a71dc)
	 * and init_cmd_send_tlv (0x0ee9bc..0x0ef1dc):
	 *   x28+0x110 (p+0xf0, x22+0x10c @ 0x3a701c) = 0x20 (32)
	 *   x28+0x11c (p+0xfc, x22+0xec  @ 0x3a6ff8) = 4
	 *   x28+0x130 (p+0x110, x22+0x170 @ 0x3a710c -> 0xeefcc) |= 0x4000 */
	if (init_res_ext2) {
		venice_wmi_w32(p + 0xf0u, 0x20u);
		venice_wmi_w32(p + 0xfcu, 4u);
		host_svc_val |= 0x4000u;
	}
	if (v136_fl1) {
		/* Strips stray 0x1000 | 0xc000 | 0x4000000: gives 0x401c0600 (f2=1) or 0x001c0400 (f2=0). */
		flag1_val &= ~VENICE_WMI_RSRC_FLAG1_STRAY;
	}
	if (v136_cnt) {
		venice_wmi_w32(p + 0xdcu, 7u);  /* wma_rx_service_ready_event @ 0x3a9e08..0x3a9e28 */
		venice_wmi_w32(p + 0x154u, 1u); /* gApfv6DisableOffloadBitmap def=1 @ tbl+0xbce8 */
	}
	if (v136 && v136->srex_p344_p350) {
		/* init_deinit_service_ext_ready_event_handler @ 0x38a9c..0x38ab0 ->
		 * init_cmd_send_tlv @ 0xeedb0 ([x28+0x10c] = p+0xec) & 0xeebec ([x28+0x120] = p+0x100). */
		if (v136->has_srex_p344) {
			venice_wmi_w32(p + 0xecu, v136->srex_p344);
		}
		if (v136->srex_p350 != 0u) {
			venice_wmi_w32(p + 0x100u, v136->srex_p350);
		}
	}
	if (v136_srex && svc != NULL) {
		if (venice_wmi_svc_host_present(svc, 115u)) {
			venice_wmi_w32(p + 0xd8u, venice_wmi_svc_host_enabled(svc, 115u) ? 1u : 0u);
		}
		if (venice_wmi_svc_host_present(svc, 162u)) {
			flag1_val = (flag1_val & ~0x00080000u) |
			    (venice_wmi_svc_host_enabled(svc, 162u) ? 0x00080000u : 0u);
		}
		if (venice_wmi_svc_host_present(svc, 163u)) {
			flag1_val = (flag1_val & ~0x00100000u) |
			    (venice_wmi_svc_host_enabled(svc, 163u) ? 0x00100000u : 0u);
		}
		if (venice_wmi_svc_host_present(svc, 182u)) {
			flag1_val = (flag1_val & ~0x04000000u) |
			    (venice_wmi_svc_host_enabled(svc, 182u) ? 0x04000000u : 0u);
		}
		if (venice_wmi_svc_host_present(svc, 246u)) {
			host_cap_val = (host_cap_val & ~0x00000008u) |
			    (venice_wmi_svc_host_enabled(svc, 246u) ? 0x00000008u : 0u);
		}
		if (venice_wmi_svc_host_present(svc, 303u)) {
			host_cap_val = (host_cap_val & ~0x00004000u) |
			    (venice_wmi_svc_host_enabled(svc, 303u) ? 0x00004000u : 0u);
		}
		if (venice_wmi_svc_host_present(svc, 313u)) {
			host_cap_val = (host_cap_val & ~0x01000000u) |
			    (venice_wmi_svc_host_enabled(svc, 313u) ? 0x01000000u : 0u);
		}
		if (venice_wmi_svc_host_present(svc, 366u)) {
			host_cap_val = (host_cap_val & ~0x02000000u) |
			    (venice_wmi_svc_host_enabled(svc, 366u) ? 0x02000000u : 0u);
		}
		if (venice_wmi_svc_host_present(svc, 365u)) {
			host_svc_val = (host_svc_val & ~0x20000000u) |
			    (venice_wmi_svc_host_enabled(svc, 365u) ? 0x20000000u : 0u);
		}
	}
	if (v136_opt) {
		host_svc_val = (host_svc_val & ~0x01800000u) | 0x01000000u; /* b24 instead of b23 (0xef0ec) */
	}
	if (v136_b31) {
		flag1_val |= 0x80000000u; /* g_enable_pci_gen (0xeecac) */
	}
	if (v136_smem) {
		host_cap_val |= 0x00008000u; /* gEnableSmemMailbox (0xeec4c) */
	}
	if (v136_epm) {
		host_svc_val |= 0x00100000u; /* epm_enable (0xeec64) */
	}
	if (v138_susp) {
		host_svc_val |= 0x000000c0u; /* sap/go bus suspend (0xeeef4, 0xeef08) */
	}
	if (v138_b25) {
		host_svc_val |= 0x02000000u; /* [x22+0x185] (0xef160) */
	}
	venice_wmi_w32(p + 0xb0u, flag1_val);
	venice_wmi_w32(p + 0x110u, host_svc_val);
	venice_wmi_w32(p + 0x114u, host_cap_val);
	venice_wmi_w32(p + 0x118u, 0x00000010u);/* unconditional 16 (eebf8) */
	if (init_res_ext) {
		venice_wmi_w32(p + 0x124u, 2u); /* nan_ndp_max_sessions */
		venice_wmi_w32(p + 0x128u, 1u); /* nan_max_ndi */
		venice_wmi_w32(p + 0x144u, 5u); /* max_conc_cxns */
		venice_wmi_w32(p + 0x148u, 2u); /* sta_mlo_conn_max_num */
	}
	p += 352u;

	/* host_mem_chunks array (tag=0x12, len=num_chunks*20) */
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_ARRAY_STRUC, chunks_bytes);
	p += 4u;
	for (uint32_t i = 0u; i < num_chunks; i++) {
		venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_MEM_CHUNK, 0x10u);
		venice_wmi_w32(p + 0x04u, chunks[i].req_id);
		venice_wmi_w32(p + 0x08u, (uint32_t)(chunks[i].iova & 0xffffffffULL));
		venice_wmi_w32(p + 0x0cu, chunks[i].size);
		venice_wmi_w32(p + 0x10u, (uint32_t)(chunks[i].iova >> 32));
		p += 20u;
	}

	/* Stock init_cmd_send_tlv (0xef368..0xef4b4): when hw_mode_id != 0xb, append
	 * wmi_hw_mode_config (tag=0x203, len=0xc) + band_to_mac ARRAY_STRUC (tag=0x12,
	 * entries tag=0x24b len=0xc). */
	if (emit_hm) {
		venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_HW_MODE_CFG, 0x0cu);
		venice_wmi_w32(p + 0x04u, 0u);
		venice_wmi_w32(p + 0x08u, hm->hw_mode_id);
		venice_wmi_w32(p + 0x0cu, nb2m);
		p += 16u;
		venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_ARRAY_STRUC, (uint16_t)(nb2m * 16u));
		p += 4u;
		for (uint32_t i = 0u; i < nb2m; i++) {
			venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_BAND_TO_MAC, 0x0cu);
			venice_wmi_w32(p + 0x04u, hm->b2m[i].pdev_id);
			venice_wmi_w32(p + 0x08u, hm->b2m[i].start_freq);
			venice_wmi_w32(p + 0x0cu, hm->b2m[i].end_freq);
			p += 16u;
		}
	}
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_INIT, tlv_len);
}

static inline uint16_t
venice_wmi_pack_init_cmd_v4(uint8_t *out, uint16_t out_cap, uint8_t ep,
    const struct venice_wmi_mem_chunk *chunks, uint32_t num_chunks,
    bool extra_flags, const struct venice_wmi_init_hw_mode *hm, bool stock_flags_v2,
    bool init_res_ext, bool init_res_ext2)
{
	return venice_wmi_pack_init_cmd_v5(out, out_cap, ep, chunks, num_chunks,
	    extra_flags, hm, stock_flags_v2, init_res_ext, init_res_ext2, NULL);
}

static inline uint16_t
venice_wmi_pack_init_cmd_v3(uint8_t *out, uint16_t out_cap, uint8_t ep,
    const struct venice_wmi_mem_chunk *chunks, uint32_t num_chunks,
    bool extra_flags, const struct venice_wmi_init_hw_mode *hm, bool stock_flags_v2,
    bool init_res_ext)
{
	return venice_wmi_pack_init_cmd_v4(out, out_cap, ep, chunks, num_chunks,
	    extra_flags, hm, stock_flags_v2, init_res_ext, false);
}

static inline uint16_t
venice_wmi_pack_init_cmd_v2(uint8_t *out, uint16_t out_cap, uint8_t ep,
    const struct venice_wmi_mem_chunk *chunks, uint32_t num_chunks,
    bool extra_flags, const struct venice_wmi_init_hw_mode *hm, bool stock_flags_v2)
{
	return venice_wmi_pack_init_cmd_v3(out, out_cap, ep, chunks, num_chunks,
	    extra_flags, hm, stock_flags_v2, false);
}

static inline uint16_t
venice_wmi_pack_init_cmd_ex(uint8_t *out, uint16_t out_cap, uint8_t ep,
    const struct venice_wmi_mem_chunk *chunks, uint32_t num_chunks, bool extra_flags)
{
	return venice_wmi_pack_init_cmd_v2(out, out_cap, ep, chunks, num_chunks,
	    extra_flags, NULL, false);
}

static inline uint16_t
venice_wmi_pack_init_cmd(uint8_t *out, uint16_t out_cap, uint8_t ep,
    const struct venice_wmi_mem_chunk *chunks, uint32_t num_chunks)
{
	return venice_wmi_pack_init_cmd_ex(out, out_cap, ep, chunks, num_chunks, false);
}

/* Decode benign WMI_LOG_SUPPORTED_EVENTID (0x16005, tag=0x18d, len=8)
 * (qca_cld3_fig_v2.ko:wma_log_supported_evt_handler @ 0x3aa15c). */
static inline bool
venice_wmi_parse_log_supported(const uint8_t *wmi, uint16_t wmi_len,
    uint32_t *out_addr, uint32_t *out_size)
{
	if (!wmi || wmi_len < 16u) return false;
	if (venice_wmi_r32(wmi) != VENICE_WMI_EVT_LOG_SUPPORTED) return false;
	uint16_t tlen = venice_wmi_r16(wmi + 4u);
	uint16_t ttag = venice_wmi_r16(wmi + 6u);
	if (ttag != VENICE_WMI_TLV_LOG_SUPPORTED || tlen < 8u || wmi_len < 16u) return false;
	if (out_addr) *out_addr = venice_wmi_r32(wmi + 8u);
	if (out_size) *out_size = venice_wmi_r32(wmi + 12u);
	return true;
}

struct venice_wmi_ready {
	bool valid;
	uint32_t sw_ver;
	uint32_t abi_ver;
	uint8_t mac[6];
	uint32_t status;
	uint8_t num_mac_list;
	bool mac_from_list;
};

static inline bool
venice_wmi_mac_nonzero(const uint8_t mac[6])
{
	return (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) != 0u;
}

static inline bool
venice_wmi_parse_ready_event(const uint8_t *wmi, uint16_t wmi_len, struct venice_wmi_ready *out)
{
	memset(out, 0, sizeof(*out));
	if (!wmi || wmi_len < 4u + 0x28u) return false;
	if (venice_wmi_r32(wmi) != VENICE_WMI_EVT_READY) return false;
	const uint8_t *fp = wmi + 4u;
	uint16_t flen = venice_wmi_r16(fp);
	if (flen < 0x24u) return false;
	/* Note: both qca_cld3_fig_v2.ko and qca_cld3_peach_v2.ko use evt_attr_list id=0x2:
	 *   [0] tag=0x23 elen=80 (flen=0x4c): abi_ver(24 B) @ +0x04..+0x1b,
	 *       mac_addr(8 B) @ +0x1c..+0x23, status @ +0x24, num_extra_mac_addr @ +0x2c.
	 *   [1] tag=0x13 (ARRAY_FIXED) elen=8: wmi_mac_addr entries directly at pos+4
	 *       with NO inner 4 B TLV header (init_deinit_ready_event_handler @ 0x38f2c..0x38f84).
	 * Allow truncated dumps (e.g. 64 B capture of 0x4c fixed_param) to still extract header
	 * fields cleanly; only read trailing mac_addr_list when fully in bounds. */
	if (wmi_len < 4u + 0x28u) return false;
	out->sw_ver = venice_wmi_r32(fp + 0x04u);
	out->abi_ver = venice_wmi_r32(fp + 0x08u);
	/* ready_extract_mac_addr_tlv (0xef698..0xef6dc): LE u32 @ +0x1c, u16 @ +0x20 */
	out->mac[0] = fp[0x1cu];
	out->mac[1] = fp[0x1du];
	out->mac[2] = fp[0x1eu];
	out->mac[3] = fp[0x1fu];
	out->mac[4] = fp[0x20u];
	out->mac[5] = fp[0x21u];
	out->status = venice_wmi_r32(fp + 0x24u);
	/* ready_extract_mac_addr_list_tlv (0xef6e4..0xef6f8): count @ fp+0x2c */
	if (flen >= 0x2cu && (uint32_t)(4u + 0x30u) <= (uint32_t)wmi_len) {
		out->num_mac_list = (uint8_t)(venice_wmi_r32(fp + 0x2cu) & 0xffu);
	}
	uint32_t fp_end = 4u + 4u + (uint32_t)venice_wmi_align4(flen);
	if (!venice_wmi_mac_nonzero(out->mac) && out->num_mac_list > 0u &&
	    fp_end + 4u <= (uint32_t)wmi_len) {
		uint16_t pos = (uint16_t)fp_end;
		uint16_t alen = venice_wmi_r16(wmi + pos);
		uint16_t atag = venice_wmi_r16(wmi + pos + 2u);
		if ((uint32_t)(pos + 4u + alen) <= (uint32_t)wmi_len) {
			const uint8_t *m = NULL;
			if (atag == VENICE_WMI_TLV_ARRAY_FIXED && alen >= 8u) {
				/* Stock Fig/Peach v2: ARRAY_FIXED (0x13) of 8 B wmi_mac_addr */
				m = wmi + pos + 4u;
			} else if (atag == VENICE_WMI_TLV_ARRAY_STRUC && alen >= 12u) {
				/* Legacy fallback: ARRAY_STRUC (0x12) with 4 B inner TLV hdr */
				m = wmi + pos + 8u;
			}
			if (m != NULL && venice_wmi_mac_nonzero(m)) {
				memcpy(out->mac, m, 6u);
				out->mac_from_list = true;
			}
		}
	}
	out->valid = true;
	return true;
}

/* Pack WMI_VDEV_DELETE_CMDID (0x5002) (send_vdev_delete_cmd_tlv @ 0xe4120). */
static inline uint16_t
venice_wmi_pack_vdev_delete(uint8_t *out, uint16_t out_cap, uint8_t ep, uint32_t vdev_id)
{
	const uint16_t tlv_len = 8u;
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	venice_wmi_tlv_hdr(out + 12u, VENICE_WMI_TLV_VDEV_DELETE_FP, 4u);
	venice_wmi_w32(out + 16u, vdev_id & 0xffu);
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_VDEV_DELETE, tlv_len);
}

/* Pack WMI_VDEV_CREATE_CMDID (0x5001) for STA vdev (send_vdev_create_cmd_tlv @ 0xe3e78 +
 * vdev_create_add_mlo_params @ 0x5c09dc: appends mandatory 4 B empty ARRAY_STRUC 0x00120000
 * when with_mlo_tail=true (tlv_len=0x60 / total 108 B); with_4e7_tail=true additionally
 * appends stock 12 B ARRAY_STRUC (0x00120008, tag=0x4e7 len=4 val=0) per 0xe4044..0xe4070
 * yielding tlv_len=0x6c / total 120 B). */
static inline uint16_t
venice_wmi_pack_vdev_create_v3(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint32_t pdev_id, const uint8_t mac[6],
    bool with_mlo_tail, bool with_4e7_tail)
{
	uint16_t tlv_len = (uint16_t)(0x5cu + (with_mlo_tail ? 4u : 0u) +
	    ((with_mlo_tail && with_4e7_tail) ? 12u : 0u));
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || !mac || total_bytes > out_cap) return 0u;

	memset(out, 0, total_bytes);
	uint8_t *p = out + 12u;
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_VDEV_CREATE_FP, 0x34u);
	venice_wmi_w32(p + 0x04u, vdev_id);
	venice_wmi_w32(p + 0x08u, VENICE_WMI_VDEV_TYPE_STA);
	venice_wmi_w32(p + 0x0cu, 0u); /* subtype */
	p[0x10u] = mac[0]; p[0x11u] = mac[1]; p[0x12u] = mac[2]; p[0x13u] = mac[3];
	p[0x14u] = mac[4]; p[0x15u] = mac[5];
	venice_wmi_w32(p + 0x18u, 2u); /* num_cfg_txrx_streams */
	venice_wmi_w32(p + 0x1cu, pdev_id); /* pdev_id (ops+0xe70: host 0 -> target 1) */
	venice_wmi_w32(p + 0x20u, 0u); /* flags */
	venice_wmi_w32(p + 0x24u, 0u); /* vdev_stats_id */

	/* cfg_txrx_streams array (tag=0x12, len=0x20 = 2 x 16 B TLV entries of tag=0x19b len=0xc;
	 * verified against send_vdev_create_cmd_tlv @ 0xe3fd0..0xe403c) */
	venice_wmi_tlv_hdr(p + 0x38u, VENICE_WMI_TLV_ARRAY_STRUC, 0x20u);
	venice_wmi_tlv_hdr(p + 0x3cu, VENICE_WMI_TLV_VDEV_STREAMS, 0x0cu);
	venice_wmi_w32(p + 0x40u, 0u); /* band 2.4 GHz */
	venice_wmi_w32(p + 0x44u, 2u); /* supported_tx_streams */
	venice_wmi_w32(p + 0x48u, 2u); /* supported_rx_streams */
	venice_wmi_tlv_hdr(p + 0x4cu, VENICE_WMI_TLV_VDEV_STREAMS, 0x0cu);
	venice_wmi_w32(p + 0x50u, 1u); /* band 5 GHz */
	venice_wmi_w32(p + 0x54u, 2u);
	venice_wmi_w32(p + 0x58u, 2u);
	if (with_mlo_tail) {
		/* Non-MLO STA trailing empty MLO array (vdev_create_add_mlo_params @ 0x5c0a50) */
		venice_wmi_tlv_hdr(p + 0x5cu, VENICE_WMI_TLV_ARRAY_STRUC, 0x00u);
		if (with_4e7_tail) {
			/* Stock STA vdev_create trailing array (send_vdev_create_cmd_tlv @ 0xe4044..0xe4070) */
			venice_wmi_tlv_hdr(p + 0x60u, VENICE_WMI_TLV_ARRAY_STRUC, 0x08u);
			venice_wmi_tlv_hdr(p + 0x64u, VENICE_WMI_TLV_VDEV_CREATE_4E7, 0x04u);
			venice_wmi_w32(p + 0x68u, 0u);
		}
	}

	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_VDEV_CREATE, tlv_len);
}

static inline uint16_t
venice_wmi_pack_vdev_create_v2(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint32_t pdev_id, const uint8_t mac[6], bool with_mlo_tail)
{
	return venice_wmi_pack_vdev_create_v3(out, out_cap, ep, vdev_id, pdev_id, mac,
	    with_mlo_tail, false);
}

static inline uint16_t
venice_wmi_pack_vdev_create_pdev(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint32_t pdev_id, const uint8_t mac[6])
{
	return venice_wmi_pack_vdev_create_v2(out, out_cap, ep, vdev_id, pdev_id, mac, false);
}

static inline uint16_t
venice_wmi_pack_vdev_create(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, const uint8_t mac[6])
{
	return venice_wmi_pack_vdev_create_pdev(out, out_cap, ep, vdev_id, 0u, mac);
}

/* Pack WMI_SCAN_CHAN_LIST_CMDID (0x3003) (send_scan_chan_list_cmd_tlv @ 0xe7ce4..0xe8140).
 * Fixed header (tag=0x4f, len=0xc) + ARRAY_STRUC (tag=0x12) of 28 B wmi_channel entries
 * (tag=0x50, len=0x18). list_flags bit 0 = APPEND (seg15 @ 0x1a678a8), bit 1 = FORCE_RESET
 * (0xe7ed8). Stock sends ONE unified list (all bands) to pdev_id=1 with FORCE_RESET (0x2). */
static inline uint16_t
venice_wmi_pack_scan_chan_list_v4(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t pdev_id, const uint32_t *freqs_mhz, uint32_t nch,
    bool passive, bool full_reg2, uint32_t list_flags, bool ieee_opclass,
    uint8_t max_pwr_half_dbm)
{
	if (!out || !freqs_mhz || nch == 0u || nch > VENICE_WMI_MAX_SCAN_CHANS) return 0u;
	uint16_t arr_bytes = (uint16_t)(nch * 28u);
	uint16_t tlv_len = (uint16_t)(16u + 4u + arr_bytes);
	uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (total_bytes > out_cap) return 0u;

	memset(out, 0, total_bytes);
	uint8_t *p = out + 12u;
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_SCAN_CHAN_LIST_FP, 0x0cu);
	venice_wmi_w32(p + 0x04u, nch);
	venice_wmi_w32(p + 0x08u, list_flags);
	venice_wmi_w32(p + 0x0cu, pdev_id);

	uint32_t mp = max_pwr_half_dbm != 0u ? (uint32_t)max_pwr_half_dbm : 0x14u;
	uint8_t *q = p + 16u;
	venice_wmi_tlv_hdr(q, VENICE_WMI_TLV_ARRAY_STRUC, arr_bytes);
	q += 4u;
	for (uint32_t i = 0u; i < nch; i++) {
		uint32_t f = freqs_mhz[i];
		uint32_t mode = (f < 3000u) ? 1u : 0u; /* MODE_11G (1) / MODE_11A (0) */
		uint32_t info = mode | (passive ? 0x80u : 0u); /* WMI_CHAN_FLAG_PASSIVE (0xe8070) */
		if (full_reg2) {
			info |= VENICE_WMI_CHAN_INFO_ALLOW_HT | VENICE_WMI_CHAN_INFO_ALLOW_VHT;
		}
		uint32_t cls = 0u;
		if (ieee_opclass) {
			cls = (f < 3000u) ? 81u : ((f < 5500u) ? 115u : 124u);
		}
		uint32_t r1 = ((mp & 0xffu) << 8) | ((mp & 0xffu) << 16) | ((cls & 0xffu) << 24);
		uint32_t r2 = full_reg2 ? (((mp & 0xffu) << 8) | ((mp & 0xffu) << 16)) : ((mp & 0xffu) << 16);
		venice_wmi_tlv_hdr(q, VENICE_WMI_TLV_CHANNEL, 0x18u);
		venice_wmi_w32(q + 0x04u, f);
		venice_wmi_w32(q + 0x08u, f);           /* band_center_freq1 */
		venice_wmi_w32(q + 0x0cu, 0u);          /* band_center_freq2 */
		venice_wmi_w32(q + 0x10u, info);
		venice_wmi_w32(q + 0x14u, r1);
		venice_wmi_w32(q + 0x18u, r2);
		q += 28u;
	}
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_SCAN_CHAN_LIST, tlv_len);
}

static inline uint16_t
venice_wmi_pack_scan_chan_list_v3(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t pdev_id, const uint32_t *freqs_mhz, uint32_t nch,
    bool passive, bool full_reg2, uint32_t list_flags, bool ieee_opclass)
{
	return venice_wmi_pack_scan_chan_list_v4(out, out_cap, ep, pdev_id, freqs_mhz, nch,
	    passive, full_reg2, list_flags, ieee_opclass, 0x14u);
}

static inline uint16_t
venice_wmi_pack_scan_chan_list_v2(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t pdev_id, const uint32_t *freqs_mhz, uint32_t nch, bool passive, bool full_reg2)
{
	return venice_wmi_pack_scan_chan_list_v3(out, out_cap, ep, pdev_id, freqs_mhz, nch,
	    passive, full_reg2, 0u, false);
}

static inline uint16_t
venice_wmi_pack_scan_chan_list_ex(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t pdev_id, const uint32_t *freqs_mhz, uint32_t nch, bool passive)
{
	return venice_wmi_pack_scan_chan_list_v2(out, out_cap, ep, pdev_id, freqs_mhz, nch, passive, false);
}

/* Pack WMI_PDEV_SET_REGDOMAIN_CMDID (0x4001, send_pdev_set_regdomain_cmd_tlv @ 0xedf60..0xee03c).
 * Note: stock qca_cld3_fig_v2.ko:reg_send_ctl_info (0x932c0..0x93308) NEVER sends 0x4001 when
 * regdb offload is active; this full packer preserves explicit ctl_2g/ctl_5g/dfs_domain fields. */
static inline uint16_t
venice_wmi_pack_pdev_set_regdomain_full(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t pdev_id, uint16_t reg_dmn, uint16_t reg_2g, uint16_t reg_5g,
    uint32_t ctl_2g, uint32_t ctl_5g, uint32_t dfs_domain)
{
	const uint16_t tlv_len = 0xe0u;
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	uint8_t *p = out + 12u;
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_PDEV_SET_REGDOMAIN, 0xdcu);
	venice_wmi_w32(p + 0x04u, pdev_id);
	venice_wmi_w32(p + 0x08u, (uint32_t)reg_dmn);
	venice_wmi_w32(p + 0x0cu, (uint32_t)reg_2g);
	venice_wmi_w32(p + 0x10u, (uint32_t)reg_5g);
	venice_wmi_w32(p + 0x14u, ctl_2g);
	venice_wmi_w32(p + 0x18u, ctl_5g);
	venice_wmi_w32(p + 0x1cu, dfs_domain);
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_PDEV_SET_REGDOMAIN, tlv_len);
}

static inline uint16_t
venice_wmi_pack_pdev_set_regdomain(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t pdev_id, uint16_t reg_dmn, uint16_t reg_2g, uint16_t reg_5g)
{
	return venice_wmi_pack_pdev_set_regdomain_full(out, out_cap, ep,
	    pdev_id, reg_dmn, reg_2g, reg_5g, 0u, 0u, 0u);
}

/* Pack WMI_STOP_SCAN_CMDID (0x3002, send_scan_stop_cmd_tlv: tag=0x4e, len=0x14, 36 B total). */
static inline uint16_t
venice_wmi_pack_stop_scan(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t scan_req_id, uint32_t scan_id, uint32_t req_type,
    uint32_t vdev_id, uint32_t pdev_id)
{
	const uint16_t tlv_len = 24u;
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	uint8_t *p = out + 12u;
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_STOP_SCAN_FP, 0x14u);
	venice_wmi_w32(p + 0x04u, scan_req_id);
	venice_wmi_w32(p + 0x08u, scan_id);
	venice_wmi_w32(p + 0x0cu, req_type);
	venice_wmi_w32(p + 0x10u, vdev_id);
	venice_wmi_w32(p + 0x14u, pdev_id);
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_STOP_SCAN, tlv_len);
}

static inline uint16_t
venice_wmi_pack_scan_chan_list(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t pdev_id, const uint32_t *freqs_mhz, uint32_t nch)
{
	return venice_wmi_pack_scan_chan_list_ex(out, out_cap, ep, pdev_id, freqs_mhz, nch, true);
}

/* Pack WMI_PDEV_SET_PARAM_CMDID (0x4003, send_pdev_param_cmd_tlv @ 0xe5b90..0xe5c84). */
static inline uint16_t
venice_wmi_pack_pdev_set_param(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t pdev_id, uint32_t param_id, uint32_t param_val)
{
	const uint16_t tlv_len = 16u;
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	uint8_t *p = out + 12u;
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_PDEV_SET_PARAM, 0x0cu);
	venice_wmi_w32(p + 0x04u, pdev_id);
	venice_wmi_w32(p + 0x08u, param_id);
	venice_wmi_w32(p + 0x0cu, param_val);
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_PDEV_SET_PARAM, tlv_len);
}

/* Pack WMI_PDEV_SET_BASE_MACADDR_CMDID (0x400d, send_set_base_macaddr_indicate_cmd_tlv
 * @ 0x6466b4..0x646758: tag=0xac len=0xc, p+0x4=pdev_id (0=WMI_PDEV_ID_SOC via ops+0xe70(0xff))). */
static inline uint16_t
venice_wmi_pack_pdev_set_base_macaddr(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t pdev_id, const uint8_t mac[6])
{
	const uint16_t tlv_len = 16u;
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || !mac || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	uint8_t *p = out + 12u;
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_PDEV_SET_BASE_MACADDR, 0x0cu);
	venice_wmi_w32(p + 0x04u, pdev_id);
	venice_wmi_w32(p + 0x08u, venice_wmi_r32(mac));
	venice_wmi_w32(p + 0x0cu, (uint32_t)venice_wmi_r16(mac + 4u));
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_PDEV_SET_BASE_MACADDR, tlv_len);
}

/* Pack WMI_START_SCAN_CMDID (0x3001) scan (exact send_scan_start_cmd_tlv @ 0xe70c0..0xe7a3c).
 * Base TLV length = 0xcc (204 B) + nch * 4; bcast=true adds wildcard SSID (36 B) +
 * broadcast BSSID [link-layer address] (8 B) => 0xf8 + nch * 4 (304 B total for 11 ch).
 * passive_150_phymode=true sets dwell_time_passive=150 ms (>102.4 ms beacon interval) and
 * encodes phymode in chan_list[31:20] (1=11G for 2.4G, 0=11A for 5G per 0xe73f8).
 * with_tail9=true appends optional empty 9th ARRAY_UINT32 (0x10) per cmd_attr_list id=0x3001. */
static inline uint16_t
venice_wmi_pack_start_scan_v3(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint32_t scan_id, uint32_t scan_req_id,
    const uint32_t *freqs_mhz, uint32_t nch,
    bool active, uint32_t max_scan_ms, bool bcast, bool passive_150_phymode,
    bool with_tail9)
{
	if (!out || !freqs_mhz || nch == 0u || nch > VENICE_WMI_MAX_SCAN_CHANS) return 0u;
	uint16_t chan_bytes = (uint16_t)(nch * 4u);
	uint16_t ssid_bytes = bcast ? 36u : 0u;
	uint16_t bssid_bytes = bcast ? 8u : 0u;
	uint16_t tail9_bytes = with_tail9 ? 4u : 0u;
	uint16_t tlv_len = (uint16_t)(0xccu + chan_bytes + ssid_bytes + bssid_bytes + tail9_bytes);
	uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (total_bytes > out_cap) return 0u;

	memset(out, 0, total_bytes);
	uint8_t *p = out + 12u;
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_START_SCAN_FP, 0xa8u);
	venice_wmi_w32(p + 0x04u, scan_id);
	venice_wmi_w32(p + 0x08u, scan_req_id);
	venice_wmi_w32(p + 0x0cu, vdev_id);
	venice_wmi_w32(p + 0x10u, 0u);                         /* scan_priority = LOW */
	venice_wmi_w32(p + 0x14u, 0x1ffu);                     /* notify_scan_events = all */
	venice_wmi_w32(p + 0x18u, 40u);                        /* dwell_time_active ms (stock 40) */
	venice_wmi_w32(p + 0x1cu, passive_150_phymode ? 150u : 80u); /* dwell_time_passive ms */
	venice_wmi_w32(p + 0x20u, 50u);                        /* min_rest_time ms (stock 50) */
	venice_wmi_w32(p + 0x24u, 500u);                       /* max_rest_time ms (stock 500) */
	venice_wmi_w32(p + 0x28u, active ? 20u : 0u);          /* repeat_probe_time ms (stock 20) */
	venice_wmi_w32(p + 0x2cu, 0u);                         /* probe_spacing_time ms */
	venice_wmi_w32(p + 0x30u, 25u);                        /* idle_time ms (stock 25) */
	venice_wmi_w32(p + 0x34u, max_scan_ms != 0u ? max_scan_ms : 1500u);
	venice_wmi_w32(p + 0x3cu, active ? VENICE_WMI_SCAN_FLAG_ACTIVE_STOCK : VENICE_WMI_SCAN_FLAG_PASSIVE);
	venice_wmi_w32(p + 0x44u, nch);                        /* num_chan */
	if (bcast) {
		venice_wmi_w32(p + 0x48u, 1u);                 /* num_bssid (0xe72fc) */
		venice_wmi_w32(p + 0x4cu, 1u);                 /* num_ssids (0xe7304) */
	}
	if (active) {
		venice_wmi_w32(p + 0x54u, 2u);                 /* n_probes */
		venice_wmi_w32(p + 0x90u, 40u);                /* dwell_time_active_2g (stock 40) */
	}

	uint8_t *q = p + 0xacu;
	venice_wmi_tlv_hdr(q, VENICE_WMI_TLV_ARRAY_UINT32, chan_bytes); /* 1. chan_list */
	q += 4u;
	for (uint32_t i = 0u; i < nch; i++) {
		uint32_t cw = freqs_mhz[i] & 0xfffffu;
		if (passive_150_phymode && freqs_mhz[i] < 3000u) {
			cw |= (1u << 20); /* MODE_11G (0xe73f8) */
		}
		venice_wmi_w32(q, cw);
		q += 4u;
	}
	venice_wmi_tlv_hdr(q, VENICE_WMI_TLV_ARRAY_FIXED, ssid_bytes);  /* 2. ssid_list (0xe767c) */
	q += 4u;
	if (bcast) {
		/* Wildcard SSID: u32 len=0 + 32 B zeroed ssid */
		q += 36u;
	}
	venice_wmi_tlv_hdr(q, VENICE_WMI_TLV_ARRAY_FIXED, bssid_bytes); /* 3. bssid_list (0xe76f0) */
	q += 4u;
	if (bcast) {
		/* Broadcast BSSID [link-layer address] (LE u32 + u16 @ 0xe76fc..0xe7708) */
		venice_wmi_w32(q, 0xffffffffu);
		venice_wmi_w32(q + 4u, 0x0000ffffu);
		q += 8u;
	}
	venice_wmi_tlv_hdr(q, VENICE_WMI_TLV_ARRAY_BYTE, 0u);   /* 4. ie_data */
	q += 4u;
	venice_wmi_tlv_hdr(q, VENICE_WMI_TLV_ARRAY_STRUC, 0u);  /* 5. scan_chan_ext */
	q += 4u;
	venice_wmi_tlv_hdr(q, VENICE_WMI_TLV_ARRAY_BYTE, 0u);   /* 6. chan_flags */
	q += 4u;
	venice_wmi_tlv_hdr(q, VENICE_WMI_TLV_ARRAY_FIXED, 0u);  /* 7. 6g_rnr */
	q += 4u;
	venice_wmi_tlv_hdr(q, VENICE_WMI_TLV_ARRAY_FIXED, 0u);  /* 8. 6g_bssid_hint */
	if (with_tail9) {
		q += 4u;
		venice_wmi_tlv_hdr(q, VENICE_WMI_TLV_ARRAY_UINT32, 0u); /* 9. optional trailing array */
	}
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_START_SCAN, tlv_len);
}

static inline uint16_t
venice_wmi_pack_start_scan_v2(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint32_t scan_id, uint32_t scan_req_id,
    const uint32_t *freqs_mhz, uint32_t nch,
    bool active, uint32_t max_scan_ms, bool bcast, bool passive_150_phymode)
{
	return venice_wmi_pack_start_scan_v3(out, out_cap, ep, vdev_id, scan_id, scan_req_id,
	    freqs_mhz, nch, active, max_scan_ms, bcast, passive_150_phymode, false);
}

static inline uint16_t
venice_wmi_pack_start_scan_full(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint32_t scan_id, uint32_t scan_req_id,
    const uint32_t *freqs_mhz, uint32_t nch,
    bool active, uint32_t max_scan_ms, bool bcast)
{
	return venice_wmi_pack_start_scan_v2(out, out_cap, ep, vdev_id, scan_id, scan_req_id,
	    freqs_mhz, nch, active, max_scan_ms, bcast, false);
}

static inline uint16_t
venice_wmi_pack_start_scan_ex(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint32_t scan_id, const uint32_t *freqs_mhz, uint32_t nch,
    bool active, uint32_t max_scan_ms)
{
	return venice_wmi_pack_start_scan_full(out, out_cap, ep, vdev_id, scan_id, 1u,
	    freqs_mhz, nch, active, max_scan_ms, false);
}

static inline uint16_t
venice_wmi_pack_start_scan(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint32_t scan_id, const uint32_t *freqs_mhz, uint32_t nch)
{
	return venice_wmi_pack_start_scan_full(out, out_cap, ep, vdev_id, scan_id, 1u,
	    freqs_mhz, nch, false, 1500u, false);
}

struct venice_wmi_chan_info {
	bool valid;
	uint32_t err_code;
	uint32_t freq_mhz;
	uint32_t cmd_flags;
	int32_t noise_floor;
	uint32_t d6;
	uint32_t d7;
	int32_t tx_pwr_range;
	int32_t tx_pwr_tp;
	uint32_t rx_frame_cnt;
	uint32_t my_rx_cc;
	int32_t rx_11b_data_dur;
	uint32_t tx_frame_cnt;
	uint32_t mac_clk_mhz;
	uint32_t d14;
	uint32_t d15;
	uint32_t d23;
	uint32_t d24;
	uint32_t cu_percent;
};

/* Exact retail channel-utilization formula from qca_cld3_fig_v2.ko:
 * wma_chan_info_event_handler (0x3a2e2c..0x3a2e5c). Uses 64-bit intermediate
 * to avoid u32 wrap on long dwells while remaining identical for normal dwells. */
static inline uint32_t
venice_wmi_chan_cu_percent(uint32_t rcc, uint32_t cc, uint32_t my_rx_cc, uint32_t tx_frm)
{
	if (cc == 0u) return 0u;
	uint32_t own = my_rx_cc + tx_frm;
	uint32_t sub = (rcc > own) ? own : 0u;
	return (uint32_t)(((uint64_t)(rcc - sub) * 100ULL) / (uint64_t)cc);
}

/* Parse WMI_CHAN_INFO_EVENTID (0x4002, tag=0x26, wma_chan_info_event_handler @ 0x3a2b40).
 * Exact field map from qca_cld3_fig_v2.ko:
 *   fp+0x04=err_code, +0x08=freq, +0x0c=cmd_flags, +0x10=noise_floor,
 *   +0x14=rx_clear_count (d6), +0x18=cycle_count (d7), +0x1c=chan_tx_pwr_range,
 *   +0x20=chan_tx_pwr_tp, +0x24=rx_frame_count, +0x28=my_bss_rx_cycle_count (d11),
 *   +0x2c=rx_11b_data_dur (d12), +0x30=tx_frame_cnt (d13), +0x34=mac_clk_mhz (d14),
 *   +0x38=d15 (saved to scheduler msg+0x34). */
static inline bool
venice_wmi_parse_chan_info(const uint8_t *wmi, uint16_t wmi_len, struct venice_wmi_chan_info *out)
{
	memset(out, 0, sizeof(*out));
	if (!wmi || wmi_len < 4u + 4u + 0x18u) return false;
	if (venice_wmi_r32(wmi) != VENICE_WMI_EVT_CHAN_INFO) return false;
	const uint8_t *fp = wmi + 4u;
	uint16_t flen = venice_wmi_r16(fp);
	uint16_t ftag = venice_wmi_r16(fp + 2u);
	if (ftag != VENICE_WMI_TLV_CHAN_INFO || flen < 0x18u ||
	    (uint32_t)(4u + 4u + flen) > (uint32_t)wmi_len) {
		return false;
	}
	out->err_code = venice_wmi_r32(fp + 0x04u);
	out->freq_mhz = venice_wmi_r32(fp + 0x08u);
	out->cmd_flags = venice_wmi_r32(fp + 0x0cu);
	out->noise_floor = (int32_t)venice_wmi_r32(fp + 0x10u);
	out->d6 = venice_wmi_r32(wmi + 0x18u);
	out->d7 = venice_wmi_r32(wmi + 0x1cu);
	if (flen >= 0x20u) out->tx_pwr_range = (int32_t)venice_wmi_r32(fp + 0x1cu);
	if (flen >= 0x24u) out->tx_pwr_tp = (int32_t)venice_wmi_r32(fp + 0x20u);
	if (flen >= 0x28u) out->rx_frame_cnt = venice_wmi_r32(fp + 0x24u);
	if (flen >= 0x2cu) out->my_rx_cc = venice_wmi_r32(fp + 0x28u);
	if (flen >= 0x30u) out->rx_11b_data_dur = (int32_t)venice_wmi_r32(fp + 0x2cu);
	if (flen >= 0x34u) out->tx_frame_cnt = venice_wmi_r32(fp + 0x30u);
	if (flen >= 0x38u) out->mac_clk_mhz = venice_wmi_r32(fp + 0x34u);
	if (flen >= 0x3cu) out->d15 = venice_wmi_r32(fp + 0x38u);
	if (wmi_len >= 0x3cu) out->d14 = venice_wmi_r32(wmi + 0x38u);
	if (wmi_len >= 0x60u) out->d23 = venice_wmi_r32(wmi + 0x5cu);
	if (wmi_len >= 0x64u) out->d24 = venice_wmi_r32(wmi + 0x60u);
	if (out->cmd_flags == 0u) {
		out->cu_percent = venice_wmi_chan_cu_percent(
		    out->d6, out->d7, out->my_rx_cc, out->tx_frame_cnt);
	}
	out->valid = true;
	return true;
}

struct venice_wmi_srex_mac_phy {
	uint32_t hw_mode_id;
	uint32_t pdev_id;       /* raw wire target pdev_id (extract_mac_phy_cap @ 0xf3104) */
	uint32_t phy_id;
	uint32_t flags;         /* supported_flags (+0x10: bits 0..6 = 11a..11be) */
	uint32_t bands;         /* supported_bands (+0x14: 1=2G, 2=5G, 3=2G+5G) */
	uint32_t tx_chain_2g;   /* +0x34 (0xf3224) */
	uint32_t rx_chain_2g;   /* +0x38 (0xf322c) */
	uint32_t tx_chain_5g;   /* +0x54 (0xf3274) */
	uint32_t rx_chain_5g;   /* +0x58 (0xf327c) */
	uint32_t low_2g;        /* +0xdc (0xf3334) */
	uint32_t high_2g;       /* +0xe0 (0xf333c) */
	uint32_t low_5g;        /* +0xe4 (0xf3344) */
	uint32_t high_5g;       /* +0xe8 (0xf334c) */
};

struct venice_wmi_srex_reg_cap {
	uint32_t phy_id;        /* +0x04 (extract_reg_cap @ 0xf3ccc) */
	uint32_t reg_domain;    /* +0x08 (0xf3cd4) */
	uint32_t low_2g;        /* +0x1c (0xf3d54) */
	uint32_t high_2g;       /* +0x20 (0xf3d5c) */
	uint32_t low_5g;        /* +0x24 (0xf3d64) */
	uint32_t high_5g;       /* +0x28 (0xf3d6c) */
};

struct venice_wmi_service_ready_ext {
	bool valid;
	uint32_t conc_scan_cfg;
	uint32_t fw_cfg;
	uint32_t he_cap_info;           /* fp+0x34 (extract_service_ready_ext_tlv @ 0xf29d4) */
	uint32_t max_bssid_rx_filters;  /* fp+0x48 (0xf2a04 -> psoc_info+0x350 -> +0x150 -> p+0x100) */
	bool has_t212;
	uint32_t t212_w04;              /* tag=0x212+0x04 (0xf2a1c -> psoc_info+0x340) */
	uint32_t t212_w08;              /* tag=0x212+0x08 (0xf2a44 -> psoc_info+0x348) */
	bool has_t214;
	uint32_t psoc_344;              /* tag=0x214+0x04 (0xf2a34 -> psoc_info+0x344 -> +0x148 -> p+0xec) */
	uint32_t num_hw_modes;
	uint32_t hw_mode_ids[8];
	uint32_t phy_bitmasks[8];
	uint32_t num_mac_phy;
	struct venice_wmi_srex_mac_phy mac_phy[4];
	uint32_t num_reg_cap;
	struct venice_wmi_srex_reg_cap reg_cap[4];
};

/* Parse WMI_SERVICE_READY_EXT_EVENTID (0x4009):
 *   - fixed_param (tag=0x1ac, len=0x4c): +0x34=he_cap_info, +0x48=max_bssid_rx_filters (0xf2a04)
 *   - hw_mode_caps ARRAY_STRUC (stride 16 B @ 0xf2f94)
 *   - mac_phy_caps ARRAY_STRUC (stride 240 B @ 0xf30e4..0xf3350)
 *   - hal_reg_cap_ext ARRAY_STRUC (stride 44 B @ 0xf3cac..0xf3d70) */
static inline bool
venice_wmi_parse_service_ready_ext(const uint8_t *wmi, uint16_t wmi_len,
    struct venice_wmi_service_ready_ext *out)
{
	memset(out, 0, sizeof(*out));
	if (!wmi || wmi_len < 12u) return false;
	if (venice_wmi_r32(wmi) != VENICE_WMI_EVT_SERVICE_READY_EXT) return false;

	uint16_t pos = 4u;
	uint16_t fp_len = venice_wmi_r16(wmi + pos);
	if ((uint32_t)(pos + 4u + fp_len) > (uint32_t)wmi_len) return false;
	const uint8_t *fp = wmi + pos;
	if (fp_len >= 0x08u) out->conc_scan_cfg = venice_wmi_r32(fp + 0x04u);
	if (fp_len >= 0x0cu) out->fw_cfg = venice_wmi_r32(fp + 0x08u);
	if (fp_len >= 0x38u) out->he_cap_info = venice_wmi_r32(fp + 0x34u);
	if (fp_len >= 0x4cu) out->max_bssid_rx_filters = venice_wmi_r32(fp + 0x48u);
	pos = (uint16_t)(pos + 4u + venice_wmi_align4(fp_len));

	while ((uint32_t)(pos + 4u) <= (uint32_t)wmi_len) {
		uint16_t tlen = venice_wmi_r16(wmi + pos);
		uint16_t ttag = venice_wmi_r16(wmi + pos + 2u);
		uint16_t step = (uint16_t)(4u + venice_wmi_align4(tlen));
		if ((uint32_t)(pos + 4u + tlen) > (uint32_t)wmi_len) break;
		if (ttag == VENICE_WMI_TLV_SREX_T212 && tlen >= 8u && !out->has_t212) {
			out->has_t212 = true;
			out->t212_w04 = venice_wmi_r32(wmi + pos + 4u);
			out->t212_w08 = venice_wmi_r32(wmi + pos + 8u);
		} else if (ttag == VENICE_WMI_TLV_SREX_T214 && tlen >= 4u && !out->has_t214) {
			out->has_t214 = true;
			out->psoc_344 = venice_wmi_r32(wmi + pos + 4u);
		} else if (ttag == VENICE_WMI_TLV_ARRAY_STRUC && tlen >= 16u) {
			const uint8_t *e = wmi + pos + 4u;
			uint16_t elen = venice_wmi_r16(e);
			uint16_t stride = (uint16_t)(4u + venice_wmi_align4(elen));
			if (stride == 16u && out->num_hw_modes == 0u) {
				uint32_t cnt = (uint32_t)(tlen / 16u);
				out->num_hw_modes = cnt;
				uint32_t cap = cnt <= 8u ? cnt : 8u;
				for (uint32_t i = 0u; i < cap; i++) {
					const uint8_t *rec = e + i * 16u;
					out->hw_mode_ids[i] = venice_wmi_r32(rec + 0x04u);
					out->phy_bitmasks[i] = venice_wmi_r32(rec + 0x08u);
				}
			} else if (stride >= 0xd0u && out->num_mac_phy == 0u) {
				uint32_t cnt = (uint32_t)(tlen / stride);
				out->num_mac_phy = cnt;
				uint32_t cap = cnt <= 4u ? cnt : 4u;
				for (uint32_t i = 0u; i < cap; i++) {
					const uint8_t *rec = e + i * stride;
					out->mac_phy[i].hw_mode_id = venice_wmi_r32(rec + 0x04u);
					out->mac_phy[i].pdev_id = venice_wmi_r32(rec + 0x08u);
					out->mac_phy[i].phy_id = venice_wmi_r32(rec + 0x0cu);
					out->mac_phy[i].flags = venice_wmi_r32(rec + 0x10u);
					out->mac_phy[i].bands = venice_wmi_r32(rec + 0x14u);
					out->mac_phy[i].tx_chain_2g = venice_wmi_r32(rec + 0x34u);
					out->mac_phy[i].rx_chain_2g = venice_wmi_r32(rec + 0x38u);
					out->mac_phy[i].tx_chain_5g = venice_wmi_r32(rec + 0x54u);
					out->mac_phy[i].rx_chain_5g = venice_wmi_r32(rec + 0x58u);
					if (stride >= 0xecu) {
						out->mac_phy[i].low_2g = venice_wmi_r32(rec + 0xdcu);
						out->mac_phy[i].high_2g = venice_wmi_r32(rec + 0xe0u);
						out->mac_phy[i].low_5g = venice_wmi_r32(rec + 0xe4u);
						out->mac_phy[i].high_5g = venice_wmi_r32(rec + 0xe8u);
					}
				}
			} else if (stride == 44u && out->num_reg_cap == 0u) {
				uint32_t cnt = (uint32_t)(tlen / 44u);
				out->num_reg_cap = cnt;
				uint32_t cap = cnt <= 4u ? cnt : 4u;
				for (uint32_t i = 0u; i < cap; i++) {
					const uint8_t *rec = e + i * 44u;
					out->reg_cap[i].phy_id = venice_wmi_r32(rec + 0x04u);
					out->reg_cap[i].reg_domain = venice_wmi_r32(rec + 0x08u);
					out->reg_cap[i].low_2g = venice_wmi_r32(rec + 0x1cu);
					out->reg_cap[i].high_2g = venice_wmi_r32(rec + 0x20u);
					out->reg_cap[i].low_5g = venice_wmi_r32(rec + 0x24u);
					out->reg_cap[i].high_5g = venice_wmi_r32(rec + 0x28u);
				}
			}
		}
		if (step == 0u) break;
		pos = (uint16_t)(pos + step);
	}
	out->valid = true;
	return true;
}

/* Check that all band_to_mac entries are well-formed (start <= end) and pairwise disjoint. */
static inline bool
venice_wmi_b2m_disjoint(const struct venice_wmi_init_hw_mode *hm)
{
	if (!hm || hm->num_band_to_mac == 0u || hm->num_band_to_mac > 4u) return false;
	for (uint32_t i = 0u; i < hm->num_band_to_mac; i++) {
		if (hm->b2m[i].start_freq == 0u || hm->b2m[i].start_freq > hm->b2m[i].end_freq) {
			return false;
		}
		for (uint32_t j = i + 1u; j < hm->num_band_to_mac; j++) {
			bool disj = (hm->b2m[i].end_freq < hm->b2m[j].start_freq) ||
			    (hm->b2m[j].end_freq < hm->b2m[i].start_freq);
			if (!disj) return false;
		}
	}
	return true;
}

/* Derive WMI_INIT hw_mode_config + band_to_mac from parsed SREX, mirroring
 * qca_cld3_fig_v2.ko:init_deinit_derive_band_to_mac_param (0x36f10..0x37198).
 * In DBS_OR_SBS (hw_mode=5) when a dual-band (bands=3) MAC pairs with a
 * 5G/6G-only (bands=2) sibling MAC (as on Fig v2: mp0=1:b3, mp1=2:b2),
 * constrain the dual-band MAC to 2.4 GHz (l2..h2) so band_to_mac ranges
 * are strictly disjoint (avoiding the overlapping 1:2312-7125 / 2:4900-7125
 * bug observed in r1032). Symmetrically clamp to 5G/6G if paired with a
 * 2G-only sibling (bands=1). */
static inline void
venice_wmi_derive_init_hw_mode(const struct venice_wmi_service_ready_ext *srex,
    struct venice_wmi_init_hw_mode *out)
{
	memset(out, 0, sizeof(*out));
	out->hw_mode_id = (srex && srex->valid && srex->num_hw_modes > 0u)
	    ? srex->hw_mode_ids[0] : VENICE_WMI_HW_MODE_DBS_OR_SBS;
	if (srex && srex->valid && srex->num_mac_phy > 0u) {
		uint32_t cap = srex->num_mac_phy <= 4u ? srex->num_mac_phy : 4u;
		uint32_t rcap = srex->num_reg_cap <= 4u ? srex->num_reg_cap : 4u;
		bool has_2g_only = false;
		bool has_5g_only = false;
		for (uint32_t i = 0u; i < cap; i++) {
			const struct venice_wmi_srex_mac_phy *mp = &srex->mac_phy[i];
			if (mp->hw_mode_id != out->hw_mode_id) continue;
			if (mp->bands == 1u) has_2g_only = true;
			else if (mp->bands == 2u) has_5g_only = true;
		}
		for (uint32_t i = 0u; i < cap && out->num_band_to_mac < 4u; i++) {
			const struct venice_wmi_srex_mac_phy *mp = &srex->mac_phy[i];
			if (mp->hw_mode_id != out->hw_mode_id) continue;
			uint32_t l2 = mp->low_2g, h2 = mp->high_2g;
			uint32_t l5 = mp->low_5g, h5 = mp->high_5g;
			for (uint32_t j = 0u; j < rcap; j++) {
				if (srex->reg_cap[j].phy_id == mp->phy_id) {
					if (l2 == 0u) l2 = srex->reg_cap[j].low_2g;
					if (h2 == 0u) h2 = srex->reg_cap[j].high_2g;
					if (l5 == 0u) l5 = srex->reg_cap[j].low_5g;
					if (h5 == 0u) h5 = srex->reg_cap[j].high_5g;
					break;
				}
			}
			uint32_t sf = 0u, ef = 0u;
			if (mp->bands == 1u) {
				sf = l2 != 0u ? l2 : 2412u;
				ef = h2 != 0u ? h2 : 2484u;
			} else if (mp->bands == 2u) {
				sf = l5 != 0u ? l5 : 4910u;
				ef = h5 != 0u ? h5 : 5885u;
			} else if (mp->bands == 3u) {
				if (has_5g_only && !has_2g_only && l2 != 0u && h2 != 0u) {
					sf = l2;
					ef = h2;
				} else if (has_2g_only && !has_5g_only && l5 != 0u && h5 != 0u) {
					sf = l5;
					ef = h5;
				} else {
					sf = l2 != 0u ? l2 : 2412u;
					ef = h5 != 0u ? h5 : 5885u;
				}
			} else {
				continue;
			}
			uint32_t idx = out->num_band_to_mac++;
			out->b2m[idx].pdev_id = mp->pdev_id != 0u ? mp->pdev_id : (idx + 1u);
			out->b2m[idx].start_freq = sf;
			out->b2m[idx].end_freq = ef;
		}
	}
	if (out->num_band_to_mac == 0u) {
		out->num_band_to_mac = 2u;
		out->b2m[0].pdev_id = 1u; out->b2m[0].start_freq = 2412u; out->b2m[0].end_freq = 2484u;
		out->b2m[1].pdev_id = 2u; out->b2m[1].start_freq = 4910u; out->b2m[1].end_freq = 5885u;
	}
}

/* Derive WMI_INIT hw_mode_config + band_to_mac matching retail SREX-MP verbatim
 * (qca_cld3_fig_v2.ko:init_deinit_derive_band_to_mac_param @ 0x370b4..0x37128):
 *   hw_mode_id = 5 (2-MAC DBS_OR_SBS)
 *   pdev=1 (phy=0, bands=3, 2G+5G): low_2g..high_5g (fallback 2312..7125)
 *   pdev=2 (phy=1, bands=2, 5G):    low_5g..high_5g (fallback 4900..7125) */
static inline void
venice_wmi_derive_init_hw_mode_srex_mp(const struct venice_wmi_service_ready_ext *srex,
    struct venice_wmi_init_hw_mode *out)
{
	memset(out, 0, sizeof(*out));
	out->hw_mode_id = VENICE_WMI_HW_MODE_DBS_OR_SBS;
	if (srex && srex->valid && srex->num_mac_phy > 0u) {
		uint32_t cap = srex->num_mac_phy <= 4u ? srex->num_mac_phy : 4u;
		uint32_t rcap = srex->num_reg_cap <= 4u ? srex->num_reg_cap : 4u;
		for (uint32_t i = 0u; i < cap && out->num_band_to_mac < 4u; i++) {
			const struct venice_wmi_srex_mac_phy *mp = &srex->mac_phy[i];
			if (mp->hw_mode_id != out->hw_mode_id) continue;
			uint32_t l2 = mp->low_2g, h2 = mp->high_2g;
			uint32_t l5 = mp->low_5g, h5 = mp->high_5g;
			for (uint32_t j = 0u; j < rcap; j++) {
				if (srex->reg_cap[j].phy_id == mp->phy_id) {
					if (l2 == 0u) l2 = srex->reg_cap[j].low_2g;
					if (h2 == 0u) h2 = srex->reg_cap[j].high_2g;
					if (l5 == 0u) l5 = srex->reg_cap[j].low_5g;
					if (h5 == 0u) h5 = srex->reg_cap[j].high_5g;
					break;
				}
			}
			uint32_t sf = 0u, ef = 0u;
			if (mp->bands == 1u) {
				sf = l2 != 0u ? l2 : 2312u;
				ef = h2 != 0u ? h2 : 2732u;
			} else if (mp->bands == 2u) {
				sf = l5 != 0u ? l5 : 4900u;
				ef = h5 != 0u ? h5 : 7125u;
			} else if (mp->bands == 3u) {
				sf = l2 != 0u ? l2 : 2312u;
				ef = h5 != 0u ? h5 : 7125u;
			} else {
				continue;
			}
			uint32_t idx = out->num_band_to_mac++;
			out->b2m[idx].pdev_id = mp->pdev_id != 0u ? mp->pdev_id : (idx + 1u);
			out->b2m[idx].start_freq = sf;
			out->b2m[idx].end_freq = ef;
		}
	}
	if (out->num_band_to_mac == 0u) {
		out->num_band_to_mac = 2u;
		out->b2m[0].pdev_id = 1u; out->b2m[0].start_freq = 2312u; out->b2m[0].end_freq = 7125u;
		out->b2m[1].pdev_id = 2u; out->b2m[1].start_freq = 4900u; out->b2m[1].end_freq = 7125u;
	}
}

/* Derive strictly disjoint hm=5 (DBS_OR_SBS) band_to_mac ranges for v137 T4 isolation:
 *   pdev=1 (phy=0): 2.4 GHz (l2..h2, fallback 2312..2732)
 *   pdev=2 (phy=1): 5/6 GHz (l5..h5, fallback 4900..7125)
 * Separates r1081's overlapping dj=0 (2312-7125 vs 4900-7125) from f2=0. */
static inline void
venice_wmi_derive_init_hw_mode_disjoint(const struct venice_wmi_service_ready_ext *srex,
    struct venice_wmi_init_hw_mode *out)
{
	venice_wmi_derive_init_hw_mode(srex, out);
	out->hw_mode_id = VENICE_WMI_HW_MODE_DBS_OR_SBS;
	if (!venice_wmi_b2m_disjoint(out)) {
		memset(out, 0, sizeof(*out));
		out->hw_mode_id = VENICE_WMI_HW_MODE_DBS_OR_SBS;
		out->num_band_to_mac = 2u;
		out->b2m[0].pdev_id = 1u; out->b2m[0].start_freq = 2312u; out->b2m[0].end_freq = 2732u;
		out->b2m[1].pdev_id = 2u; out->b2m[1].start_freq = 4900u; out->b2m[1].end_freq = 7125u;
	}
}

/* Pack WMI_FEATURE_SET_CMDID (0x404d, feature_set_cmd_send_tlv @ 0x0fba48..0x0fc1c0):
 *   TLV[0]: tag=0x456 len=0 (4 B fixed_param)
 *   TLV[1]: tag=0x10 len=0x18 (28 B ARRAY_UINT32, 6 x u32)
 * Total TLV=32 B, HTC+WMI=44 B. When words6==NULL uses minimal retail unconditional
 * baseline word[3]=0x40 (0xfc140 when w24!=2). */
static inline uint16_t
venice_wmi_pack_feature_set_404d(uint8_t *out, uint16_t out_cap, uint8_t ep,
    const uint32_t words6[6])
{
	const uint16_t tlv_len = 0x20u;
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	uint8_t *p = out + 12u;
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_FEATURE_SET_FP, 0x00u);
	venice_wmi_tlv_hdr(p + 4u, VENICE_WMI_TLV_ARRAY_UINT32, 0x18u);
	if (words6 != NULL) {
		for (uint32_t i = 0u; i < 6u; i++) {
			venice_wmi_w32(p + 8u + i * 4u, words6[i]);
		}
	} else {
		venice_wmi_w32(p + 8u + 3u * 4u, 0x40u);
	}
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_FEATURE_SET, tlv_len);
}

struct venice_wmi_service_ready_ext2 {
	bool valid;
	uint32_t reg_db_ver;
	uint32_t max_scan_radio;
	uint32_t dbs_sbs_caps;
};

/* Parse WMI_SERVICE_READY_EXT2_EVENTID (0x4022, extract_service_ready_ext2_tlv @ 0xf2c44). */
static inline bool
venice_wmi_parse_service_ready_ext2(const uint8_t *wmi, uint16_t wmi_len,
    struct venice_wmi_service_ready_ext2 *out)
{
	memset(out, 0, sizeof(*out));
	if (!wmi || wmi_len < 12u) return false;
	if (venice_wmi_r32(wmi) != VENICE_WMI_EVT_SERVICE_READY_EX2) return false;
	const uint8_t *fp = wmi + 4u;
	uint16_t fp_len = venice_wmi_r16(fp);
	if ((uint32_t)(8u + fp_len) > (uint32_t)wmi_len) return false;
	if (fp_len >= 0x08u) out->reg_db_ver = venice_wmi_r32(fp + 0x04u);
	if (fp_len >= 0x18u) out->max_scan_radio = venice_wmi_r32(fp + 0x14u);
	if (fp_len >= 0x24u) out->dbs_sbs_caps = venice_wmi_r32(fp + 0x20u);
	out->valid = true;
	return true;
}

/* Query extended service bit (>= 128) from WMI_SERVICE_AVAILABLE_EVENTID (0x0003). */
static inline bool
venice_wmi_service_avail_bit(const uint8_t *wmi, uint16_t wmi_len, uint32_t bit_idx, bool *out_val)
{
	if (!wmi || !out_val || bit_idx < 128u || wmi_len < 12u) return false;
	if (venice_wmi_r32(wmi) != VENICE_WMI_EVT_SERVICE_AVAIL) return false;
	uint16_t pos = 4u;
	while ((uint32_t)(pos + 4u) <= (uint32_t)wmi_len) {
		uint16_t tlen = venice_wmi_r16(wmi + pos);
		uint16_t ttag = venice_wmi_r16(wmi + pos + 2u);
		uint16_t tstep = (uint16_t)(4u + venice_wmi_align4(tlen));
		if ((uint32_t)(pos + 4u + tlen) > (uint32_t)wmi_len) break;
		if (ttag == VENICE_WMI_TLV_ARRAY_UINT32) {
			uint32_t rel = bit_idx - 128u;
			uint32_t widx = rel / 32u;
			uint32_t boff = rel % 32u;
			if ((widx + 1u) * 4u <= (uint32_t)tlen) {
				uint32_t word = venice_wmi_r32(wmi + pos + 4u + widx * 4u);
				*out_val = ((word >> boff) & 1u) != 0u;
				return true;
			}
			return false;
		}
		if (tstep == 0u) break;
		pos = (uint16_t)(pos + tstep);
	}
	return false;
}

struct venice_wmi_scan_ev {
	bool valid;
	uint32_t event_type;
	uint32_t reason;
	uint32_t chan_freq;
	uint32_t scan_id;
	uint32_t scan_req_id;
	uint32_t vdev_id;
};

static inline bool
venice_wmi_parse_scan_event(const uint8_t *wmi, uint16_t wmi_len, struct venice_wmi_scan_ev *out)
{
	memset(out, 0, sizeof(*out));
	if (!wmi || wmi_len < 4u + 4u + 0x10u) return false;
	if (venice_wmi_r32(wmi) != VENICE_WMI_EVT_SCAN) return false;
	const uint8_t *fp = wmi + 4u;
	uint16_t flen = venice_wmi_r16(fp);
	if (flen < 0x10u || (uint32_t)(4u + 4u + flen) > (uint32_t)wmi_len) return false;
	out->event_type = venice_wmi_r32(fp + 0x04u);
	out->reason = venice_wmi_r32(fp + 0x08u);
	out->chan_freq = venice_wmi_r32(fp + 0x0cu);
	out->scan_id = flen >= 0x14u ? venice_wmi_r32(fp + 0x10u) : 0u;
	out->scan_req_id = flen >= 0x18u ? venice_wmi_r32(fp + 0x14u) : 0u;
	out->vdev_id = flen >= 0x1cu ? venice_wmi_r32(fp + 0x18u) : 0u;
	out->valid = true;
	return true;
}

struct venice_wmi_ap_info {
	bool is_beacon_or_probe;
	uint8_t bssid[6];
	uint32_t freq_mhz;
	int32_t rssi_dbm;
	char ssid[33];
};

static inline bool
venice_wmi_parse_mgmt_rx(const uint8_t *wmi, uint16_t wmi_len, struct venice_wmi_ap_info *out)
{
	memset(out, 0, sizeof(*out));
	if (!wmi || wmi_len < 4u + 4u + 0x1cu) return false;
	if (venice_rx_mgmt_shape(wmi, wmi_len) != VENICE_RX_VALID) return false;

	const uint8_t *fp = wmi + 4u;
	uint16_t flen = venice_wmi_r16(fp);
	if (flen < 0x18u || (uint32_t)(4u + 4u + flen) > (uint32_t)wmi_len) return false;

	uint32_t chan = venice_wmi_r32(fp + 0x04u);
	uint32_t snr = venice_wmi_r32(fp + 0x08u);
	uint32_t buf_len = venice_wmi_r32(fp + 0x14u);
	uint32_t freq = flen >= 0x44u ? venice_wmi_r32(fp + 0x44u) : 0u;
	out->freq_mhz = freq != 0u ? freq : chan;
	out->rssi_dbm = (int32_t)snr - 95;

	/* Next TLV is ARRAY_BYTE (tag=0x11) containing the 802.11 management frame */
	uint16_t pos = (uint16_t)(4u + 4u + venice_wmi_align4(flen));
	if ((uint32_t)(pos + 4u) > (uint32_t)wmi_len) return false;
	uint16_t btlv_len = venice_wmi_r16(wmi + pos);
	if ((uint32_t)(pos + 4u + btlv_len) > (uint32_t)wmi_len) return false;
	uint32_t fl = buf_len <= btlv_len ? buf_len : btlv_len;
	const uint8_t *f = wmi + pos + 4u;
	if (fl < 36u) return false;

	/* 802.11 Management Beacon (0x80) or Probe Response (0x50) */
	if (f[0] != 0x80u && f[0] != 0x50u) return false;
	out->is_beacon_or_probe = true;
	memcpy(out->bssid, f + 16u, 6u);

	/* Parse tagged IEs starting at +36 for Element ID 0 (SSID) */
	uint32_t ie = 36u;
	while (ie + 2u <= fl) {
		uint8_t eid = f[ie];
		uint8_t elen = f[ie + 1u];
		ie += 2u;
		if (ie + elen > fl) break;
		if (eid == 0u) {
			uint32_t sl = elen <= 32u ? elen : 32u;
			for (uint32_t i = 0u; i < sl; i++) {
				uint8_t c = f[ie + i];
				out->ssid[i] = (c >= 0x20u && c <= 0x7eu) ? (char)c : '?';
			}
			out->ssid[sl] = '\0';
			break;
		}
		ie += elen;
	}
	return true;
}

static inline int
venice_wmi_ap_record(struct venice_wmi_ap_info *tbl, uint32_t *count, uint32_t cap,
    const struct venice_wmi_ap_info *ap)
{
	if (!tbl || !count || !ap || !ap->is_beacon_or_probe) return -1;
	for (uint32_t i = 0u; i < *count; i++) {
		if (!memcmp(tbl[i].bssid, ap->bssid, 6u)) {
			if (ap->rssi_dbm > tbl[i].rssi_dbm) tbl[i].rssi_dbm = ap->rssi_dbm;
			if (tbl[i].ssid[0] == '\0' && ap->ssid[0] != '\0') {
				memcpy(tbl[i].ssid, ap->ssid, sizeof(tbl[i].ssid));
			}
			return -1; /* duplicate */
		}
	}
	if (*count >= cap) return -1;
	uint32_t idx = *count;
	tbl[idx] = *ap;
	(*count)++;
	return (int)idx;
}

/* Pack WMI_PDEV_SET_HW_MODE_CMDID (0x401e, send_pdev_set_hw_mode_cmd_tlv @ 0xe5dec). */
static inline uint16_t
venice_wmi_pack_pdev_set_hw_mode(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t pdev_id, uint32_t hw_mode_id)
{
	const uint16_t tlv_len = 16u;
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	uint8_t *p = out + 12u;
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_HW_MODE_CFG, 0x0cu);
	venice_wmi_w32(p + 0x04u, pdev_id);
	venice_wmi_w32(p + 0x08u, hw_mode_id);
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_PDEV_SET_HW_MODE, tlv_len);
}

/* Pack WMI_VDEV_SET_PARAM_CMDID (0x5008, send_vdev_set_param_cmd_tlv @ 0xe6740). */
static inline uint16_t
venice_wmi_pack_vdev_set_param(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint32_t param_id, uint32_t param_val)
{
	const uint16_t tlv_len = 16u;
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	uint8_t *p = out + 12u;
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_VDEV_SET_PARAM, 0x0cu);
	venice_wmi_w32(p + 0x04u, vdev_id);
	venice_wmi_w32(p + 0x08u, param_id);
	venice_wmi_w32(p + 0x0cu, param_val);
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_VDEV_SET_PARAM, tlv_len);
}

/* Pack WMI_PEER_CREATE_CMDID (0x6001, send_peer_create_cmd_tlv @ 0xe53fc +
 * peer_create_add_mlo_params @ 0x5c0e78: 0x20 base + 0x0c MLO array_struct). */
static inline uint16_t
venice_wmi_pack_peer_create(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, const uint8_t mac[6], uint32_t peer_type)
{
	const uint16_t tlv_len = 44u;
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || !mac || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	uint8_t *p = out + 12u;
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_PEER_CREATE_FP, 0x1cu);
	venice_wmi_w32(p + 0x04u, vdev_id);
	venice_wmi_w32(p + 0x08u, venice_wmi_r32(mac));
	venice_wmi_w32(p + 0x0cu, (uint32_t)venice_wmi_r16(mac + 4u));
	venice_wmi_w32(p + 0x10u, peer_type);
	venice_wmi_tlv_hdr(p + 0x20u, VENICE_WMI_TLV_ARRAY_STRUC, 0x08u);
	venice_wmi_tlv_hdr(p + 0x24u, VENICE_WMI_TLV_PEER_MLO_FLAGS, 0x04u);
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_PEER_CREATE, tlv_len);
}

/* Pack WMI_PEER_DELETE_CMDID (0x6002, send_peer_delete_cmd_tlv @ 0xe4a4c +
 * peer_delete_mlo_params_size @ 0x5c149c: non-MLO 0x10 base + 0x04 empty array_struct). */
static inline uint16_t
venice_wmi_pack_peer_delete(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, const uint8_t mac[6])
{
	const uint16_t tlv_len = 20u;
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || !mac || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	uint8_t *p = out + 12u;
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_PEER_DELETE_FP, 0x0cu);
	venice_wmi_w32(p + 0x04u, vdev_id);
	venice_wmi_w32(p + 0x08u, venice_wmi_r32(mac));
	venice_wmi_w32(p + 0x0cu, (uint32_t)venice_wmi_r16(mac + 4u));
	venice_wmi_tlv_hdr(p + 0x10u, VENICE_WMI_TLV_ARRAY_STRUC, 0x00u);
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_PEER_DELETE, tlv_len);
}

/* Pack WMI_MODEM_POWER_STATE_CMDID (0x29001, send_modem_power_state_cmd_tlv @ 0xe8448..0xe84e8). */
static inline uint16_t
venice_wmi_pack_modem_power_state(uint8_t *out, uint16_t out_cap, uint8_t ep, uint32_t state)
{
	const uint16_t tlv_len = 8u;
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	venice_wmi_tlv_hdr(out + 12u, VENICE_WMI_TLV_MODEM_POWER_STATE, 4u);
	venice_wmi_w32(out + 16u, state);
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_MODEM_POWER_STATE, tlv_len);
}

/* Pack WMI_STA_POWERSAVE_MODE_CMDID (0x9001, send_set_sta_ps_mode_cmd_tlv @ 0xe8540..0xe85f4). */
static inline uint16_t
venice_wmi_pack_sta_ps_mode(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint32_t ps_mode)
{
	const uint16_t tlv_len = 12u;
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	venice_wmi_tlv_hdr(out + 12u, VENICE_WMI_TLV_STA_PS_MODE, 8u);
	venice_wmi_w32(out + 16u, vdev_id);
	venice_wmi_w32(out + 20u, ps_mode != 0u ? 1u : 0u);
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_STA_PS_MODE, tlv_len);
}

/* Pack WMI_SET_CURRENT_COUNTRY_CMDID (0x3a001, tag=0x25f len=8,
 * qca_cld3_fig_v2.ko:send_set_country_cmd_tlv @ 0xf6500..0xf65dc).
 * Note: 0x0a001 is WMI_PDEV_DFS_ENABLE_CMDID (tag=0xb1, len=4). */
static inline uint16_t
venice_wmi_pack_set_country(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t pdev_id, const char alpha2[2])
{
	const uint16_t tlv_len = 12u;
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || !alpha2 || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	venice_wmi_tlv_hdr(out + 12u, VENICE_WMI_TLV_SET_CURRENT_COUNTRY, 8u);
	venice_wmi_w32(out + 16u, pdev_id);
	out[20u] = (uint8_t)alpha2[0];
	out[21u] = (uint8_t)alpha2[1];
	out[22u] = 0u;
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_SET_CURRENT_COUNTRY, tlv_len);
}

/* Pack WMI_PDEV_SET_ANTENNA_MODE_CMDID (0x4020, tag=0x205 len=8,
 * qca_cld3_fig_v2.ko:wma_send_pdev_set_antenna_mode @ 0x3aef44..0x3aeff4).
 * Field +0x04 is pdev_id (0 = SOC); field +0x08 is tx_chains | (rx_chains << 16). */
static inline uint16_t
venice_wmi_pack_pdev_set_antenna_mode(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t pdev_id, uint32_t rx_chains, uint32_t tx_chains)
{
	const uint16_t tlv_len = 12u;
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	venice_wmi_tlv_hdr(out + 12u, VENICE_WMI_TLV_ANTENNA_MODE, 8u);
	venice_wmi_w32(out + 16u, pdev_id);
	venice_wmi_w32(out + 20u, (tx_chains & 0xffffu) | ((rx_chains & 0xffffu) << 16));
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_PDEV_SET_ANTENNA_MODE, tlv_len);
}

struct venice_wmi_hw_mode_resp {
	bool valid;
	uint32_t status;
	uint32_t cfg_hw_mode_id;
	uint32_t num_vdev_mac_entries;
};

/* Parse WMI_PDEV_SET_HW_MODE_RESP_EVENTID (0x4010, tag=0x206, len=0x10,
 * qca_cld3_fig_v2.ko:wma_pdev_set_hw_mode_resp_evt_handler @ 0x3a893c..0x3a897c:
 * fp+0x04=cmd_res/pdev, fp+0x08=status, fp+0x0c=cfg_hw_mode_id, fp+0x10=num_vdev_mac_entries). */
static inline bool
venice_wmi_parse_hw_mode_resp(const uint8_t *wmi, uint16_t wmi_len,
    struct venice_wmi_hw_mode_resp *out)
{
	memset(out, 0, sizeof(*out));
	if (!wmi || wmi_len < 24u) return false;
	if (venice_wmi_r32(wmi) != VENICE_WMI_EVT_HW_MODE_RESP) return false;
	const uint8_t *fp = wmi + 4u;
	uint16_t flen = venice_wmi_r16(fp);
	uint16_t ftag = venice_wmi_r16(fp + 2u);
	if (ftag != VENICE_WMI_TLV_HW_MODE_RESP || flen < 16u ||
	    (uint32_t)(8u + flen) > (uint32_t)wmi_len) {
		return false;
	}
	out->status = venice_wmi_r32(fp + 0x08u);
	out->cfg_hw_mode_id = venice_wmi_r32(fp + 0x0cu);
	out->num_vdev_mac_entries = venice_wmi_r32(fp + 0x10u);
	out->valid = true;
	return true;
}

struct venice_wmi_peer_create_conf {
	bool valid;
	uint32_t vdev_id;
	uint8_t mac[6];
	uint32_t status;
};

/* Parse WMI_PEER_CREATE_CONF_EVENTID (0x601a, tag=0x364, len=0x10). */
static inline bool
venice_wmi_parse_peer_create_conf(const uint8_t *wmi, uint16_t wmi_len,
    struct venice_wmi_peer_create_conf *out)
{
	memset(out, 0, sizeof(*out));
	if (!wmi || wmi_len < 24u) return false;
	if (venice_wmi_r32(wmi) != VENICE_WMI_EVT_PEER_CREATE_CONF) return false;
	const uint8_t *fp = wmi + 4u;
	uint16_t flen = venice_wmi_r16(fp);
	uint16_t ftag = venice_wmi_r16(fp + 2u);
	if (ftag != VENICE_WMI_TLV_PEER_CREATE_CONF || flen < 16u ||
	    (uint32_t)(8u + flen) > (uint32_t)wmi_len) {
		return false;
	}
	out->vdev_id = venice_wmi_r32(fp + 0x04u);
	memcpy(out->mac, fp + 0x08u, 6u);
	out->status = venice_wmi_r32(fp + 0x10u);
	out->valid = true;
	return true;
}

/* Pack WMI_PDEV_SET_DUAL_MAC_CONFIG_CMDID (0x401f, tag=0x204 len=0xc, TLV=16 B, total=28 B;
 * verified against qca_cld3_fig_v2.ko:send_pdev_set_dual_mac_config_cmd_tlv @ 0x645724..0x6457fc).
 * +0x04 = pdev_id (0 = WMI_PDEV_ID_SOC via ops+0xe70(0xff)),
 * +0x08 = concurrent_scan_config_bits, +0x0c = fw_mode_config_bits. */
static inline uint16_t
venice_wmi_pack_pdev_set_dual_mac_config(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t pdev_id, uint32_t scan_cfg_bits, uint32_t fw_mode_cfg_bits)
{
	const uint16_t tlv_len = 0x10u;
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	uint8_t *p = out + 12u;
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_DUAL_MAC_CONFIG, 0x0cu);
	venice_wmi_w32(p + 0x04u, pdev_id);
	venice_wmi_w32(p + 0x08u, scan_cfg_bits);
	venice_wmi_w32(p + 0x0cu, fw_mode_cfg_bits);
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_PDEV_SET_DUAL_MAC_CONFIG, tlv_len);
}

/* Pack WMI_PDEV_SET_ELNA_BYPASS_CMDID (0x1d01b, tag=0x337 len=8, TLV=12 B, total=24 B;
 * verified against qca_cld3_fig_v2.ko:send_set_elna_bypass_cmd_tlv @ 0x617094..0x61711c
 * and os_if_fwol_set_elna_bypass @ 0x616a74..0x616a88).
 * +0x04 = vdev_id, +0x08 = bypass (0 = eLNA active / bypass disabled). */
static inline uint16_t
venice_wmi_pack_set_elna_bypass(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint32_t bypass)
{
	const uint16_t tlv_len = 0x0cu;
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	uint8_t *p = out + 12u;
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_ELNA_BYPASS, 0x08u);
	venice_wmi_w32(p + 0x04u, vdev_id & 0xffu);
	venice_wmi_w32(p + 0x08u, bypass);
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_SET_ELNA_BYPASS, tlv_len);
}

/* Pack WMI_COEX_CONFIG_CMDID (0x29003, tag=0x20a len=0x20, TLV=36 B, total=48 B;
 * verified against qca_cld3_fig_v2.ko:send_coex_config_cmd_tlv @ 0x0efc40..0x0efcfc).
 * +0x04 = vdev_id, +0x08 = config_type (e.g. 0x0c BTC_MODE), +0x0c..+0x20 = arg1..arg6. */
static inline uint16_t
venice_wmi_pack_coex_config(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint32_t config_type, const uint32_t args[6])
{
	const uint16_t tlv_len = 0x24u;
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	uint8_t *p = out + 12u;
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_COEX_CONFIG, 0x20u);
	venice_wmi_w32(p + 0x04u, vdev_id);
	venice_wmi_w32(p + 0x08u, config_type);
	if (args != NULL) {
		for (uint32_t i = 0u; i < 6u; i++) {
			venice_wmi_w32(p + 0x0cu + i * 4u, args[i]);
		}
	}
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_COEX_CONFIG, tlv_len);
}

#define VENICE_WMI_COEX_EXT_COUNT 5u

static inline uint32_t
venice_wmi_coex_ext_type(uint8_t step)
{
	static const uint32_t types[VENICE_WMI_COEX_EXT_COUNT] = {
		0x13u, 0x18u, 0x19u, 0x1au, 0x1bu,
	};

	return step < VENICE_WMI_COEX_EXT_COUNT ? types[step] : 0u;
}

static inline bool
venice_wmi_coex_ext_ready(bool enabled, bool prev_ok, uint8_t step,
    uint64_t now_us, uint64_t last_t0_us, uint8_t wmi_ep, uint8_t credits)
{
	if (!enabled || !prev_ok || step >= VENICE_WMI_COEX_EXT_COUNT) {
		return false;
	}
	if (wmi_ep == 0u || credits == 0u) {
		return false;
	}
	return step == 0u || (now_us >= last_t0_us && (now_us - last_t0_us) >= 15000ULL);
}

/* Parameters matching qca_cld3_fig_v2.ko:send_vdev_nss_chain_params_cmd_tlv @ 0x0e4214..0x0e434c. */
struct venice_wmi_nss_chain_params {
	uint32_t num_tx_chains_2g;      /* src+0x00 -> wire+0x08 */
	uint32_t num_tx_chains_5g;      /* src+0x04 -> wire+0x20 */
	uint32_t num_rx_chains_2g;      /* src+0x08 -> wire+0x0c */
	uint32_t num_rx_chains_5g;      /* src+0x0c -> wire+0x24 */
	uint32_t tx_nss_2g;             /* src+0x10 -> wire+0x10 */
	uint32_t tx_nss_5g;             /* src+0x14 -> wire+0x28 */
	uint32_t rx_nss_2g;             /* src+0x18 -> wire+0x14 */
	uint32_t rx_nss_5g;             /* src+0x1c -> wire+0x2c */
	uint32_t sub20_2g;              /* src+0x20 -> wire+0x18 */
	uint32_t sub20_5g;              /* src+0x24 -> wire+0x1c */
	uint32_t num_tx_chains_11b;     /* src+0x28 -> wire+0x30 */
	uint8_t  nss_2g_tx_chain;       /* src+0x2c -> wire+0x38 */
	uint8_t  nss_5g_tx_chain;       /* src+0x2d -> wire+0x40 */
	uint8_t  nss_2g_rx_chain;       /* src+0x2e -> wire+0x34 */
	uint8_t  nss_5g_rx_chain;       /* src+0x2f -> wire+0x3c */
	uint32_t disable_tx_bitmap;     /* src+0x30 -> wire+0x44 */
	uint32_t disable_rx_bitmap;     /* src+0x34 -> wire+0x48 */
	bool     force_mode;            /* wire+0x4c = force_mode ? 1 : 0 (src+0x38 ^ 1 in retail) */
};

/* Pack WMI_VDEV_SET_NSS_CHAIN_PARAMS_CMDID (0x5021, tag=0x2fb len=0x4c, TLV=80 B, total=92 B;
 * verified byte-for-byte against send_vdev_nss_chain_params_cmd_tlv @ 0x0e4214..0x0e434c). */
static inline uint16_t
venice_wmi_pack_vdev_nss_chain_params(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, const struct venice_wmi_nss_chain_params *np)
{
	const uint16_t tlv_len = 0x50u;
	const uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (!out || !np || total_bytes > out_cap) return 0u;
	memset(out, 0, total_bytes);
	uint8_t *p = out + 12u;
	venice_wmi_tlv_hdr(p, VENICE_WMI_TLV_VDEV_NSS_CHAIN_PARAMS, 0x4cu);
	venice_wmi_w32(p + 0x04u, vdev_id & 0xffu);
	venice_wmi_w32(p + 0x08u, np->num_tx_chains_2g);
	venice_wmi_w32(p + 0x0cu, np->num_rx_chains_2g);
	venice_wmi_w32(p + 0x10u, np->tx_nss_2g);
	venice_wmi_w32(p + 0x14u, np->rx_nss_2g);
	venice_wmi_w32(p + 0x18u, np->sub20_2g);
	venice_wmi_w32(p + 0x1cu, np->sub20_5g);
	venice_wmi_w32(p + 0x20u, np->num_tx_chains_5g);
	venice_wmi_w32(p + 0x24u, np->num_rx_chains_5g);
	venice_wmi_w32(p + 0x28u, np->tx_nss_5g);
	venice_wmi_w32(p + 0x2cu, np->rx_nss_5g);
	venice_wmi_w32(p + 0x30u, np->num_tx_chains_11b);
	venice_wmi_w32(p + 0x34u, (uint32_t)np->nss_2g_rx_chain);
	venice_wmi_w32(p + 0x38u, (uint32_t)np->nss_2g_tx_chain);
	venice_wmi_w32(p + 0x3cu, (uint32_t)np->nss_5g_rx_chain);
	venice_wmi_w32(p + 0x40u, (uint32_t)np->nss_5g_tx_chain);
	venice_wmi_w32(p + 0x44u, np->disable_tx_bitmap);
	venice_wmi_w32(p + 0x48u, np->disable_rx_bitmap);
	venice_wmi_w32(p + 0x4cu, np->force_mode ? 1u : 0u);
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_VDEV_SET_NSS_CHAIN_PARAMS, tlv_len);
}

/* Decode TLMM GPIO CFG (+0x0) and IO (+0x4) fields (pinctrl-msm.c / tlmm.h). */
static inline void
venice_pinmon_decode_gpio(uint32_t cfg, uint32_t io,
    uint32_t *out_dir_oe, uint32_t *out_in, uint32_t *out_out)
{
	if (out_dir_oe) *out_dir_oe = (cfg >> 9) & 1u;
	if (out_in) *out_in = io & 1u;
	if (out_out) *out_out = (io >> 1) & 1u;
}

/* P0 bootarg headroom alias (`wifi_fig_audits=1`) and safe default `audit_er1 = sample_cap`
 * when `fig_session=1 && wifi_cap_sample=1` and `wifi_er1_audit` is absent. Explicit
 * per-flag bootargs always win; stock_cx and other safety guards are never loosened. */
struct venice_fig_audit_in {
	bool fig_mode;
	bool fig_audits;
	bool has_mhi_caps;   uint32_t mhi_caps;
	bool has_er2_audit;  uint32_t er2_audit;
	bool has_m3_cap;     uint32_t m3_cap;
	bool has_mlo_cap;    uint32_t mlo_cap;
	bool has_cap_sample; uint32_t cap_sample;
	bool has_er1_audit;  uint32_t er1_audit;
	bool perst_trace;
	bool rc_watch_ok;
	bool stop_ok;
	bool wlfw_on;
	bool trace_ms_nz;
	bool wlfw_trace_nz;
	bool smmu_s1_clean;
};

struct venice_fig_audit_out {
	bool inspect_mhi_caps;
	bool audit_er2;
	bool inspect_m3;
	bool inspect_mlo;
	bool sample_cap;
	bool audit_er1;
};

static inline void
venice_fig_resolve_audits(const struct venice_fig_audit_in *in, struct venice_fig_audit_out *out)
{
	memset(out, 0, sizeof(*out));
	if (!in) return;
	bool alias = in->fig_mode && in->fig_audits && in->stop_ok;
	uint32_t caps = in->has_mhi_caps ? in->mhi_caps : (alias ? 1u : 0u);
	uint32_t er2 = in->has_er2_audit ? in->er2_audit : (alias ? 1u : 0u);
	uint32_t m3 = in->has_m3_cap ? in->m3_cap : (alias ? 1u : 0u);
	uint32_t mlo = in->has_mlo_cap ? in->mlo_cap : (alias ? 1u : 0u);
	uint32_t samp = in->has_cap_sample ? in->cap_sample : (alias ? 1u : 0u);
	uint32_t er1 = in->has_er1_audit ? in->er1_audit : (alias ? 1u : 0u);

	out->inspect_mhi_caps = (caps == 1u) && in->perst_trace && in->rc_watch_ok &&
	    in->stop_ok && in->wlfw_on && in->trace_ms_nz;
	out->audit_er2 = (er2 == 1u) && out->inspect_mhi_caps && in->wlfw_trace_nz;
	out->inspect_m3 = (m3 == 1u) && out->audit_er2 && in->smmu_s1_clean;
	out->inspect_mlo = (mlo == 1u) && out->inspect_m3;
	out->sample_cap = (samp == 1u) && out->inspect_mlo;
	if (!in->has_er1_audit && in->fig_mode && out->sample_cap) {
		out->audit_er1 = out->sample_cap;
	} else {
		out->audit_er1 = (er1 == 1u) && out->sample_cap;
	}
}

/* v142: opt-in FWLOG, PDEV temperature, stats request, and SINGLE_MAC WMI_INIT (hm=0) helpers. */
static inline void
venice_wmi_init_single_mac_hm(struct venice_wmi_init_hw_mode *out)
{
	if (!out) return;
	memset(out, 0, sizeof(*out));
	out->hw_mode_id = 0u; /* WMI_HOST_HW_MODE_SINGLE */
	out->num_band_to_mac = 0u;
}

static inline uint16_t
venice_wmi_pack_pdev_get_temp(uint8_t *out, uint16_t out_cap, uint8_t ep, uint32_t pdev_id)
{
	uint16_t tlv_len = 8u; /* tag=0xea, len=4, pdev_id */
	if (!out || out_cap < (uint16_t)(12u + tlv_len)) return 0u;
	memset(out, 0, 12u + tlv_len);
	venice_wmi_tlv_hdr(out + 12u, VENICE_WMI_TLV_PDEV_GET_TEMP_CMD, 4u);
	venice_wmi_w32(out + 16u, pdev_id);
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_PDEV_GET_TEMPERATURE, tlv_len);
}

static inline uint16_t
venice_wmi_pack_request_stats(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t stats_id, uint32_t vdev_id, uint32_t pdev_id)
{
	/* fixed_param (tag=0x8f, len=20): stats_id, vdev_id, peer_macaddr[6]+pad[2], pdev_id */
	uint16_t tlv_len = 24u;
	if (!out || out_cap < (uint16_t)(12u + tlv_len)) return 0u;
	memset(out, 0, 12u + tlv_len);
	venice_wmi_tlv_hdr(out + 12u, VENICE_WMI_TLV_REQUEST_STATS_CMD, 20u);
	venice_wmi_w32(out + 16u, stats_id);
	venice_wmi_w32(out + 20u, vdev_id);
	venice_wmi_w32(out + 32u, pdev_id);
	return venice_wmi_wrap_htc(out, ep, VENICE_WMI_CMD_REQUEST_STATS, tlv_len);
}

static inline bool
venice_wmi_parse_pdev_temp_evt(const uint8_t *wmi, uint16_t wmi_len,
    int32_t *out_temp_c, uint32_t *out_pdev_id, uint16_t *out_tag)
{
	if (!wmi || wmi_len < 12u) return false;
	if (venice_wmi_r32(wmi) != VENICE_WMI_EVT_PDEV_TEMPERATURE) return false;
	uint16_t tlen = venice_wmi_r16(wmi + 4u);
	uint16_t ttag = venice_wmi_r16(wmi + 6u);
	if (tlen < 4u || (uint32_t)(8u + tlen) > (uint32_t)wmi_len) return false;
	if (out_tag) *out_tag = ttag;
	if (out_temp_c) *out_temp_c = (int32_t)venice_wmi_r32(wmi + 8u);
	if (out_pdev_id) *out_pdev_id = (tlen >= 8u) ? venice_wmi_r32(wmi + 12u) : 0u;
	return true;
}

static inline bool
venice_wmi_is_fwlog_evt(uint32_t cmd_id)
{
	return (cmd_id >= 0x16001u && cmd_id <= 0x16005u) ||
	       cmd_id == VENICE_WMI_EVT_DEBUG_MESG ||
	       cmd_id == VENICE_WMI_EVT_UPDATE_STATS ||
	       cmd_id == VENICE_WMI_EVT_DEBUG_PRINT ||
	       cmd_id == VENICE_WMI_EVT_DIAG_DATA_CONT ||
	       cmd_id == VENICE_WMI_EVT_DIAG_EVENT;
}

static inline uint16_t
venice_wmi_fmt_ascii(char *dst, uint16_t dst_cap, const uint8_t *src, uint16_t len)
{
	if (!dst || dst_cap == 0u) return 0u;
	uint16_t n = len < (uint16_t)(dst_cap - 1u) ? len : (uint16_t)(dst_cap - 1u);
	for (uint16_t i = 0u; i < n; i++) {
		uint8_t c = src ? src[i] : 0u;
		dst[i] = (c >= 0x20u && c <= 0x7eu) ? (char)c : '.';
	}
	dst[n] = '\0';
	return n;
}

/* v143: decoupled FWLOG / RFCLK-RO / INIT hm=0 / post-scan TEMP / post-scan STATS helpers. */
#define VENICE_WMI_P143_FWLOG             (1u << 0) /* pure enable_fwlog=1 ONLY (NO TEMP/STATS) */
#define VENICE_WMI_P143_RFCLK_RO          (1u << 1) /* RFCLK-RO + MEM-POST (same as v142 bit1) */
#define VENICE_WMI_P143_INIT_HM0          (1u << 2) /* WMI_INIT hm=0 SINGLE_MAC (same as v142 bit2) */
#define VENICE_WMI_P143_POST_TEMP         (1u << 3) /* post-scan TEMP-TX ONLY (after scan_done + credit) */
#define VENICE_WMI_P143_POST_STATS        (1u << 4) /* post-scan STATS-TX ONLY (after scan_done + credit) */
#define VENICE_WMI_P143_CE2_DRAIN_CAP     8u
#define VENICE_WMI_P143_FWLOG_LINE_CAP    28u
#define VENICE_WMI_P143_DIAG_DUMP_FRAMES  4u
#define VENICE_WMI_P143_DIAG_DUMP_BYTES   192u
#define VENICE_WMI_P143_DIAG_CHUNK_BYTES  48u
#define VENICE_WMI_P143_RING_EXCERPTS_MAX 8u
#define VENICE_WMI_P143_RING_HDR_BYTES    64u
#define VENICE_WMI_P143_RING_REC_BYTES    32u

static inline uint32_t
venice_wmi_p143_effective(uint32_t p143, uint32_t p142)
{
	/* Legacy wifi_p142 bits 0..2 map to pure fwlog (0), rfclk_ro+mem_post (1),
	 * and init_hm0 (2); pre-scan TEMP-TX/STATS-TX is intentionally never emitted. */
	return p143 | (p142 & 0x7u);
}

static inline uint32_t
venice_wmi_ce2_drain_cap(uint32_t eff_p143)
{
	return (eff_p143 & VENICE_WMI_P143_FWLOG) != 0u
	    ? VENICE_WMI_P143_CE2_DRAIN_CAP : 1u;
}

static inline bool
venice_wmi_p143_can_send_post_temp(uint32_t eff_p143, bool scan_done,
    bool already_sent, uint8_t wmi_ep, uint8_t ep_cred)
{
	return (eff_p143 & VENICE_WMI_P143_POST_TEMP) != 0u &&
	       scan_done && !already_sent && wmi_ep != 0u && ep_cred > 0u;
}

static inline bool
venice_wmi_p143_can_send_post_stats(uint32_t eff_p143, bool scan_done,
    bool already_sent, bool wait_temp_first, uint8_t wmi_ep, uint8_t ep_cred)
{
	return (eff_p143 & VENICE_WMI_P143_POST_STATS) != 0u &&
	       scan_done && !already_sent && !wait_temp_first && wmi_ep != 0u && ep_cred > 0u;
}

static inline bool
venice_wmi_diag_chunk_bounds(uint16_t wmi_len, uint16_t chunk_idx,
    uint16_t *out_off, uint16_t *out_len)
{
	uint16_t max_dump = wmi_len < VENICE_WMI_P143_DIAG_DUMP_BYTES
	    ? wmi_len : VENICE_WMI_P143_DIAG_DUMP_BYTES;
	if (chunk_idx >= (VENICE_WMI_P143_DIAG_DUMP_BYTES / VENICE_WMI_P143_DIAG_CHUNK_BYTES))
		return false;
	uint16_t off = (uint16_t)(chunk_idx * VENICE_WMI_P143_DIAG_CHUNK_BYTES);
	if (off >= max_dump) return false;
	uint16_t rem = (uint16_t)(max_dump - off);
	if (out_off) *out_off = off;
	if (out_len) *out_len = rem <= VENICE_WMI_P143_DIAG_CHUNK_BYTES
	    ? rem : VENICE_WMI_P143_DIAG_CHUNK_BYTES;
	return true;
}

static inline bool
venice_wmi_has_ascii_run(const uint8_t *buf, uint32_t len, uint32_t min_run)
{
	if (!buf || min_run == 0u || len < min_run) return false;
	uint32_t run = 0u;
	for (uint32_t i = 0u; i < len; i++) {
		uint8_t c = buf[i];
		if (c >= 0x20u && c <= 0x7eu) {
			run++;
			if (run >= min_run) return true;
		} else {
			run = 0u;
		}
	}
	return false;
}

static inline uint16_t
venice_wmi_extract_ascii_runs(char *dst, uint16_t dst_cap,
    const uint8_t *src, uint32_t src_len, uint32_t min_run)
{
	if (!dst || dst_cap == 0u) return 0u;
	uint16_t out_n = 0u;
	uint16_t max_out = (uint16_t)(dst_cap - 1u);
	if (src && min_run > 0u) {
		uint32_t i = 0u;
		while (i < src_len && out_n < max_out) {
			while (i < src_len && !(src[i] >= 0x20u && src[i] <= 0x7eu)) i++;
			uint32_t start = i;
			while (i < src_len && (src[i] >= 0x20u && src[i] <= 0x7eu)) i++;
			if (i - start >= min_run) {
				if (out_n > 0u && out_n < max_out) dst[out_n++] = ' ';
				for (uint32_t j = start; j < i && out_n < max_out; j++) {
					dst[out_n++] = (char)src[j];
				}
			}
		}
	}
	if (out_n == 0u && max_out >= 1u) {
		dst[out_n++] = '.';
	}
	dst[out_n] = '\0';
	return out_n;
}

struct venice_fwlog_diag_info {
	bool     parsed;
	bool     fig_outer_hdr;
	uint16_t tlv_tag;
	uint16_t tlv_len;
	uint16_t hdr_off;
	uint32_t diag_type;
	uint32_t diag_ts;
	uint32_t diag_id;
	uint32_t diag_len;
	uint32_t rec_count;
};

static inline bool
venice_wmi_parse_diag_event(const uint8_t *wmi, uint16_t wmi_len,
    struct venice_fwlog_diag_info *out, char *asc_out, uint16_t asc_cap)
{
	if (!out) return false;
	memset(out, 0, sizeof(*out));
	if (asc_out && asc_cap > 0u) asc_out[0] = '\0';
	if (!wmi || wmi_len < 8u) return false;
	if (venice_wmi_r32(wmi) != VENICE_WMI_EVT_DIAG_EVENT) return false;

	uint16_t tlv_len = venice_wmi_r16(wmi + 4u);
	uint16_t tlv_tag = venice_wmi_r16(wmi + 6u);
	uint16_t avail = (uint16_t)(wmi_len - 8u);
	uint16_t pay_len = (tlv_len > 0u && tlv_len < avail) ? tlv_len : avail;
	const uint8_t *pay = wmi + 8u;

	out->parsed = true;
	out->tlv_tag = tlv_tag;
	out->tlv_len = tlv_len;
	out->hdr_off = 8u;
	out->diag_len = pay_len;

	if (pay_len >= 24u && venice_wmi_r32(pay) == 0u &&
	    venice_wmi_r32(pay + 4u) == 0u && venice_wmi_r32(pay + 8u) != 0u) {
		/* Fig v2 0x1d011 outer 24-byte wrapper (observed in r1106):
		 * real diagnostic payload begins at wmi offset 32. */
		out->fig_outer_hdr = true;
		out->hdr_off = 32u;
		out->diag_type = venice_wmi_r32(pay + 8u);
		out->diag_ts = venice_wmi_r32(pay + 12u);
		out->diag_id = (uint32_t)venice_wmi_r16(pay + 20u);
		out->diag_len = (uint32_t)(pay_len - 24u);
	} else if (pay_len >= 12u) {
		uint32_t w0 = venice_wmi_r32(pay);
		uint16_t rtype = venice_wmi_r16(pay);
		uint16_t rlen = venice_wmi_r16(pay + 2u);
		if (rtype <= 8u && rlen >= 8u && rlen <= pay_len) {
			out->diag_type = (uint32_t)rtype;
			out->diag_len = (uint32_t)rlen;
			out->diag_ts = venice_wmi_r32(pay + 4u);
			out->diag_id = venice_wmi_r32(pay + 8u);
		} else {
			out->diag_type = w0;
			out->diag_ts = venice_wmi_r32(pay + 4u);
			out->diag_id = venice_wmi_r32(pay + 8u);
			out->diag_len = pay_len;
		}
	}

	uint32_t end_off = 8u + (uint32_t)pay_len;
	uint32_t off = (uint32_t)out->hdr_off;
	for (uint32_t iter = 0u; iter < 32u && off + 12u <= end_off; iter++) {
		uint16_t rtype = venice_wmi_r16(wmi + off);
		uint16_t rlen = venice_wmi_r16(wmi + off + 2u);
		if (rtype <= 5u && rlen >= 12u && rlen <= 1492u && off + (uint32_t)rlen <= end_off) {
			out->rec_count++;
			uint32_t step = ((uint32_t)rlen + 3u) & ~3u;
			if (step == 0u || off + step <= off) break;
			off += step;
		} else {
			break;
		}
	}

	if (asc_out && asc_cap > 0u) {
		uint32_t scan_off = (uint32_t)out->hdr_off;
		uint32_t scan_len = (scan_off < end_off) ? (end_off - scan_off) : 0u;
		venice_wmi_extract_ascii_runs(asc_out, asc_cap, wmi + scan_off, scan_len, 4u);
	}
	return true;
}

static inline bool
venice_fwlog_ring_resolve_range(uint64_t ls_addr, uint64_t ls_size,
    uint64_t seg_iova, uint64_t seg_sz, uint64_t *out_off)
{
	if (ls_size == 0ULL || seg_sz == 0ULL) return false;
	if (seg_sz > UINT64_MAX - seg_iova) return false;
	if (ls_size > UINT64_MAX - ls_addr) return false;
	if (ls_addr < seg_iova) return false;
	uint64_t off = ls_addr - seg_iova;
	if (off >= seg_sz) return false;
	if (ls_size > seg_sz - off) return false;
	if (out_off) *out_off = off;
	return true;
}

struct venice_fwlog_ring_excerpt {
	uint32_t off;
	uint16_t len;
	uint8_t  data[VENICE_WMI_P143_RING_REC_BYTES];
};

struct venice_fwlog_ring_summary {
	uint32_t hdr_len;
	uint8_t  hdr[VENICE_WMI_P143_RING_HDR_BYTES];
	uint32_t nz_dwords;
	uint32_t excerpt_cnt;
	struct venice_fwlog_ring_excerpt excerpts[VENICE_WMI_P143_RING_EXCERPTS_MAX];
};

static inline void
venice_fwlog_ring_scan(const uint8_t *ring, size_t ring_sz,
    struct venice_fwlog_ring_summary *out)
{
	if (!out) return;
	memset(out, 0, sizeof(*out));
	if (!ring || ring_sz == 0u) return;

	uint32_t hlen = ring_sz < VENICE_WMI_P143_RING_HDR_BYTES
	    ? (uint32_t)ring_sz : VENICE_WMI_P143_RING_HDR_BYTES;
	out->hdr_len = hlen;
	memcpy(out->hdr, ring, hlen);

	uint32_t nz = 0u;
	for (size_t off = 0u; off + 4u <= ring_sz; off += 4u) {
		uint32_t w = 0u;
		memcpy(&w, ring + off, sizeof(w));
		if (w != 0u) nz++;
	}
	out->nz_dwords = nz;

	if (ring_sz <= VENICE_WMI_P143_RING_HDR_BYTES) return;
	size_t next_off = VENICE_WMI_P143_RING_HDR_BYTES;
	/* Pass 1: capture up to 4 initial non-zero 32-byte windows. */
	for (size_t off = VENICE_WMI_P143_RING_HDR_BYTES;
	     off < ring_sz && out->excerpt_cnt < 4u;
	     off += VENICE_WMI_P143_RING_REC_BYTES) {
		size_t chunk = (ring_sz - off) < VENICE_WMI_P143_RING_REC_BYTES
		    ? (ring_sz - off) : VENICE_WMI_P143_RING_REC_BYTES;
		bool any = false;
		for (size_t i = 0u; i < chunk; i++) {
			if (ring[off + i] != 0u) { any = true; break; }
		}
		if (any) {
			struct venice_fwlog_ring_excerpt *ex = &out->excerpts[out->excerpt_cnt++];
			ex->off = (uint32_t)off;
			ex->len = (uint16_t)chunk;
			memcpy(ex->data, ring + off, chunk);
			next_off = off + VENICE_WMI_P143_RING_REC_BYTES;
		}
	}
	/* Pass 2: capture up to 4 additional non-zero windows that either follow
	 * a zero gap or carry a printable ASCII run (>= 4 chars). */
	bool prev_zero = false;
	for (size_t off = next_off;
	     off < ring_sz && out->excerpt_cnt < VENICE_WMI_P143_RING_EXCERPTS_MAX;
	     off += VENICE_WMI_P143_RING_REC_BYTES) {
		size_t chunk = (ring_sz - off) < VENICE_WMI_P143_RING_REC_BYTES
		    ? (ring_sz - off) : VENICE_WMI_P143_RING_REC_BYTES;
		bool any = false;
		for (size_t i = 0u; i < chunk; i++) {
			if (ring[off + i] != 0u) { any = true; break; }
		}
		if (!any) {
			prev_zero = true;
			continue;
		}
		if (prev_zero || venice_wmi_has_ascii_run(ring + off, (uint32_t)chunk, 4u)) {
			struct venice_fwlog_ring_excerpt *ex = &out->excerpts[out->excerpt_cnt++];
			ex->off = (uint32_t)off;
			ex->len = (uint16_t)chunk;
			memcpy(ex->data, ring + off, chunk);
		}
		prev_zero = false;
	}
}

/* v144: scan-window FWLOG (0x07000000 record parser + top-12 histogram),
 * ring tail backward scan, 0x27007 full hex, and STATS-HEX helpers. */
#define VENICE_WMI_P144_SCAN_DIAG          (1u << 5) /* bit5 (32) */
#define VENICE_FWLOG_V2_REC_MAGIC          0x07000000u /* wire bytes 00 00 00 07 */
#define VENICE_WMI_P144_PRE_DIAG_FRAMES    2u
#define VENICE_WMI_P144_SCAN_DIAG_FRAMES   3u
#define VENICE_WMI_P144_PRE_LINE_CAP       13u /* ini(1) + log_sup(1) + 2*(1+4) + 1 misc */
#define VENICE_WMI_P144_SCAN_LINE_CAP      15u /* 3*(1+4): 3 sum + 12 SCANHEX */
#define VENICE_WMI_P144_FWLOG_HEX_LINE_CAP 30u
#define VENICE_WMI_P144_27007_DUMP_BYTES   128u
#define VENICE_WMI_P144_STATS_DUMP_BYTES   192u
#define VENICE_WMI_P144_STATS_HEX_PRE_CAP  1u
#define VENICE_WMI_P144_STATS_HEX_POST_CAP 2u
#define VENICE_WMI_P144_HIST_SLOTS         128u
#define VENICE_WMI_P144_HIST_TOP_N         12u
#define VENICE_WMI_P144_REC_MAX_ITERS      256u

/* v145: bit6 (64) enables dual-snapshot full 356 B STATS-HEX (cap 384 B, <= 8 chunks)
 * tagged at=pre / at=post plus FWLOG-TOP first-seen (ts, len, args[0..5]) emission. */
#define VENICE_WMI_P145_DUAL_STATS         (1u << 6) /* bit6 (64) */
#define VENICE_WMI_P145_STATS_DUMP_BYTES   384u
#define VENICE_WMI_P145_STATS_CHUNKS_MAX   8u
#define VENICE_WMI_P145_PRE_STATS_WAIT_US  150000ULL
#define VENICE_WMI_P145_HIST_ARGS_MAX      6u
#define VENICE_WMI_P145_FWLOG_TOP_N        8u

static inline uint32_t
venice_wmi_p144_effective(uint32_t p144, uint32_t p143, uint32_t p142)
{
	return p144 | venice_wmi_p143_effective(p143, p142);
}

static inline uint32_t
venice_wmi_p145_effective(uint32_t p145, uint32_t p144, uint32_t p143, uint32_t p142)
{
	return p145 | venice_wmi_p144_effective(p144, p143, p142);
}

static inline bool
venice_wmi_p145_can_send_pre_stats(uint32_t eff_p145, bool wmi_ready,
    bool prereq_done, bool vdev_sent, bool scan_sent, bool already_sent,
    uint8_t wmi_ep, uint8_t ep_credit)
{
	return (eff_p145 & VENICE_WMI_P145_DUAL_STATS) != 0u &&
	       (eff_p145 & VENICE_WMI_P143_POST_STATS) != 0u &&
	       wmi_ready && prereq_done && !vdev_sent && !scan_sent &&
	       !already_sent && wmi_ep != 0u && ep_credit > 0u;
}

static inline bool
venice_wmi_p145_pre_stats_done(uint32_t eff_p145, bool sent, bool got_rsp,
    uint64_t now_us, uint64_t t0_us)
{
	if ((eff_p145 & (VENICE_WMI_P145_DUAL_STATS | VENICE_WMI_P143_POST_STATS)) !=
	    (VENICE_WMI_P145_DUAL_STATS | VENICE_WMI_P143_POST_STATS)) {
		return true;
	}
	if (sent && got_rsp) return true;
	if (t0_us == 0ULL) return false;
	return now_us >= t0_us && (now_us - t0_us) >= VENICE_WMI_P145_PRE_STATS_WAIT_US;
}

static inline bool
venice_wmi_is_stats_evt(uint32_t cmd_id)
{
	return cmd_id == VENICE_WMI_EVT_UPDATE_STATS ||
	       cmd_id == VENICE_WMI_EVT_STATS_RESP;
}

static inline bool
venice_wmi_chunk_bounds(uint16_t wmi_len, uint16_t max_dump, uint16_t chunk_bytes,
    uint16_t chunk_idx, uint16_t *out_off, uint16_t *out_len)
{
	if (chunk_bytes == 0u || max_dump == 0u || wmi_len == 0u) return false;
	uint32_t cap = wmi_len < max_dump ? (uint32_t)wmi_len : (uint32_t)max_dump;
	uint32_t off = (uint32_t)chunk_idx * (uint32_t)chunk_bytes;
	if (off >= cap) return false;
	uint32_t rem = cap - off;
	if (out_off) *out_off = (uint16_t)off;
	if (out_len) *out_len = (uint16_t)(rem <= (uint32_t)chunk_bytes ? rem : (uint32_t)chunk_bytes);
	return true;
}

struct venice_fwlog_hist_entry {
	uint8_t  mod_id;
	uint8_t  first_len;
	uint16_t msg_id;
	uint32_t count;
	uint32_t first_ts;
	uint8_t  first_nargs;
	uint8_t  pad[3];
	uint32_t first_args[VENICE_WMI_P145_HIST_ARGS_MAX];
};

struct venice_fwlog_hist {
	uint32_t frames;
	uint32_t frames_pre;
	uint32_t frames_post;
	uint32_t records;
	uint32_t trunc_recs;
	uint32_t uniq_overflow;
	uint16_t n_slots;
	uint16_t pad;
	struct venice_fwlog_hist_entry slots[VENICE_WMI_P144_HIST_SLOTS];
};

static inline void
venice_fwlog_hist_add_slots_ex(struct venice_fwlog_hist_entry *slots, uint16_t max_slots,
    uint16_t *n_slots, uint32_t *uniq_overflow, uint8_t mod_id,
    uint16_t msg_id, uint32_t ts_ticks, uint8_t payload_len,
    const uint32_t *args, uint8_t nargs)
{
	if (!slots || !n_slots || max_slots == 0u) return;
	for (uint16_t i = 0u; i < *n_slots && i < max_slots; i++) {
		if (slots[i].mod_id == mod_id && slots[i].msg_id == msg_id) {
			if (slots[i].count < UINT32_MAX) slots[i].count++;
			return;
		}
	}
	if (*n_slots < max_slots) {
		struct venice_fwlog_hist_entry *e = &slots[(*n_slots)++];
		memset(e, 0, sizeof(*e));
		e->mod_id = mod_id;
		e->first_len = payload_len;
		e->msg_id = msg_id;
		e->count = 1u;
		e->first_ts = ts_ticks;
		if (args && nargs > 0u) {
			uint8_t cap = nargs <= VENICE_WMI_P145_HIST_ARGS_MAX
			    ? nargs : VENICE_WMI_P145_HIST_ARGS_MAX;
			e->first_nargs = cap;
			for (uint8_t ai = 0u; ai < cap; ai++) {
				e->first_args[ai] = args[ai];
			}
		}
	} else if (uniq_overflow && *uniq_overflow < UINT32_MAX) {
		(*uniq_overflow)++;
	}
}

static inline void
venice_fwlog_hist_add_ex(struct venice_fwlog_hist *h, uint8_t mod_id,
    uint16_t msg_id, uint32_t ts_ticks, uint8_t payload_len,
    const uint32_t *args, uint8_t nargs)
{
	if (!h) return;
	venice_fwlog_hist_add_slots_ex(h->slots, VENICE_WMI_P144_HIST_SLOTS,
	    &h->n_slots, &h->uniq_overflow, mod_id, msg_id, ts_ticks,
	    payload_len, args, nargs);
}

static inline void
venice_fwlog_hist_add(struct venice_fwlog_hist *h, uint8_t mod_id, uint16_t msg_id)
{
	venice_fwlog_hist_add_ex(h, mod_id, msg_id, 0u, 0u, NULL, 0u);
}

static inline uint32_t
venice_fwlog_hist_top_slots_scratch(const struct venice_fwlog_hist_entry *slots,
    uint16_t n_slots, uint16_t max_slots, struct venice_fwlog_hist_entry *out_top,
    uint32_t max_out, uint8_t *used_scratch)
{
	if (!slots || !out_top || !used_scratch || max_out == 0u || max_slots == 0u) return 0u;
	uint16_t n = n_slots <= max_slots ? n_slots : max_slots;
	uint32_t want = max_out < (uint32_t)n ? max_out : (uint32_t)n;
	memset(used_scratch, 0, max_slots);
	uint32_t got = 0u;
	for (uint32_t k = 0u; k < want; k++) {
		int32_t best = -1;
		for (uint16_t i = 0u; i < n; i++) {
			if (used_scratch[i] != 0u || slots[i].count == 0u) continue;
			if (best < 0) {
				best = (int32_t)i;
				continue;
			}
			const struct venice_fwlog_hist_entry *cand = &slots[i];
			const struct venice_fwlog_hist_entry *cur = &slots[best];
			if (cand->count > cur->count ||
			    (cand->count == cur->count &&
			     (cand->mod_id < cur->mod_id ||
			      (cand->mod_id == cur->mod_id && cand->msg_id < cur->msg_id)))) {
				best = (int32_t)i;
			}
		}
		if (best < 0) break;
		used_scratch[best] = 1u;
		out_top[got++] = slots[best];
	}
	return got;
}

static inline uint32_t
venice_fwlog_hist_top_scratch(const struct venice_fwlog_hist *h,
    struct venice_fwlog_hist_entry *out_top, uint32_t max_out, uint8_t *used_scratch)
{
	if (!h) return 0u;
	return venice_fwlog_hist_top_slots_scratch(h->slots, h->n_slots,
	    VENICE_WMI_P144_HIST_SLOTS, out_top, max_out, used_scratch);
}

static inline uint32_t
venice_fwlog_hist_top(const struct venice_fwlog_hist *h,
    struct venice_fwlog_hist_entry *out_top, uint32_t max_out)
{
	uint8_t used[VENICE_WMI_P144_HIST_SLOTS];
	return venice_fwlog_hist_top_scratch(h, out_top, max_out, used);
}

/* v146: feature bits 7..9, 256-slot FWLOG histogram, full-body target record capture,
 * CE2 burst-drain yield cap, p145 dual-stats reply classifier, 0x401f DBS payload helper,
 * and secondary SMMU SMR/S2CR selection helpers for SID 0xc0f (qcom,cnss-direct-link). */
#define VENICE_WMI_P146_PDEV2_RECFULL      (1u << 7) /* bit7 (128) */
#define VENICE_WMI_P146_DUALMAC_DBS        (1u << 8) /* bit8 (256) */
#define VENICE_WMI_P146_DIRECT_LINK        (1u << 9) /* bit9 (512) */
#define VENICE_WMI_P146_EARLY_STATS        (1u << 10) /* bit10 (1024): 0x16001 right on WMI_READY */
#define VENICE_WMI_P146_RESTORE_GPIO18     (1u << 11) /* bit11 (2048): restore TLMM gpio18 func=1 before wlan_en */
#define VENICE_WMI_P146_INIT_HEX           (1u << 12) /* bit12 (4096): INITF + Window A (f=14..15 [111,119]ms + f=21..23 [147,156]ms) full 1460B INITHEX */
#define VENICE_WMI_P146_RECFULL_V148       (1u << 13) /* bit13 (8192): 8-target x 2-sample RECFULL2 */
#define VENICE_WMI_P146_INITHEX_WINB       (1u << 14) /* bit14 (16384): select Window B (f=29..31 [175,185]ms) full 1460B INITHEX */
#define VENICE_WMI_P146_INITHEX_WINC       (1u << 15) /* bit15 (32768): select Window C (f=2..7 [15,96]ms) or w/ bit14 Window D (f=24..28 [156,172]ms) */
#define VENICE_WMI_P146_COEX_EXT_BT        (1u << 16) /* bit16 (65536): opt-in WMI_COEX_CONFIG (0x29003) ext types 0x13,0x18..0x1b (bt=3 friendly, <700B) */
#define VENICE_WMI_P146_COEX_BTC_FDD       (1u << 17) /* bit17 (131072): opt-in BTC_MODE=1 (FDD) on type=0x18 only (0x0c stays 0) */
#define VENICE_WMI_P146_MCI_SUMMARY        (1u << 19) /* bit19 + bit7: aggregate Data20 MCI in the existing histogram pass */
#define VENICE_WMI_P146_INITHEX_WINE       (1u << 18) /* bit18 (262144 / 0x40000): Window E timestamp-gated post-COEX/SCAN_START 0x1d011 INITHEX (max 4 frames) */
#define VENICE_FWLOG_QTIMER_TICKS_PER_MS   19200u
#define VENICE_WMI_P148_LINE_MAX_BYTES     148u
#define VENICE_WMI_P148_INITF_MAX          32u
#define VENICE_WMI_P148_INITHEX_FRAMES_MAX 5u /* v150: <= 5 full 1460B frames per run (Win A/B/D) */
#define VENICE_WMI_P151_INITHEX_WINC_MAX   6u /* v151: <= 6 full 1460B frames for Window C (f=2..7) */
#define VENICE_WMI_P148_INITHEX_DUMP_BYTES 1460u /* full frame (37 lines @ 40B) */
#define VENICE_WMI_P148_INITHEX_CHUNK_BYTES 40u /* 67B worst pfx (f=999,dt=9999,off=1420,wlen=65535) + 80 hex + '\n' = 148B */
#define VENICE_WMI_P148_INITHEX_MIN_MS     111u /* Window A1 default start */
#define VENICE_WMI_P148_INITHEX_MAX_MS     119u /* Window A1 default end */
#define VENICE_WMI_P150_WINA1_MIN_F        14u
#define VENICE_WMI_P150_WINA1_MAX_F        15u
#define VENICE_WMI_P150_WINA1_MIN_MS       111u
#define VENICE_WMI_P150_WINA1_MAX_MS       119u
#define VENICE_WMI_P150_WINA1_MAX_FRAMES   2u
#define VENICE_WMI_P150_WINA2_MIN_F        21u
#define VENICE_WMI_P150_WINA2_MAX_F        23u
#define VENICE_WMI_P150_WINA2_MIN_MS       147u
#define VENICE_WMI_P150_WINA2_MAX_MS       156u
#define VENICE_WMI_P150_WINA2_MAX_FRAMES   3u
#define VENICE_WMI_P150_WINB_MIN_F         29u
#define VENICE_WMI_P150_WINB_MAX_F         31u
#define VENICE_WMI_P150_WINB_MIN_MS        175u
#define VENICE_WMI_P150_WINB_MAX_MS        185u
#define VENICE_WMI_P150_WINB_MAX_FRAMES    3u
#define VENICE_WMI_P151_WINC_MIN_F         2u
#define VENICE_WMI_P151_WINC_MAX_F         7u
#define VENICE_WMI_P151_WINC_MIN_MS        15u
#define VENICE_WMI_P151_WINC_MAX_MS        96u
#define VENICE_WMI_P151_WINC_MAX_FRAMES    6u
#define VENICE_WMI_P151_WIND_MIN_F         24u
#define VENICE_WMI_P151_WIND_MAX_F         28u
#define VENICE_WMI_P151_WIND_MIN_MS        156u
#define VENICE_WMI_P151_WIND_MAX_MS        172u
#define VENICE_WMI_P151_WIND_MAX_FRAMES    5u
#define VENICE_WMI_P153_WINE_MIN_DT_MS     650u
#define VENICE_WMI_P153_WINE_MAX_DT_MS     1050u
#define VENICE_WMI_P153_WINE_MAX_FRAMES    4u
#define VENICE_WMI_P150_D1MON_FAST_POLL_US 1000u /* 1ms poll when INITHEX active for <1ms edge alignment */
#define VENICE_WMI_P148_RECFULL2_TARGETS   8u
#define VENICE_WMI_P148_RECFULL2_SAMPLES   2u
#define VENICE_WMI_P146_HIST_SLOTS         256u
#define VENICE_WMI_P146_RECFULL_MAX_BYTES  64u
#define VENICE_WMI_P146_RECFULL_TARGETS    6u
#define VENICE_WMI_P146_CE2_SPIN_MAX       4u
#define VENICE_WMI_P146_CE2_YIELD_US       500u
#define VENICE_SMMU_DL_STREAM              0xc0fu
#define VENICE_SMMU_DL_STREAM_MASK         0u

static inline bool
venice_wmi_p147_want_recfull(uint32_t eff_p146, uint32_t raw_p146)
{
	return ((eff_p146 & VENICE_WMI_P146_PDEV2_RECFULL) != 0u) ||
	       ((raw_p146 & VENICE_WMI_P143_POST_STATS) != 0u);
}

static inline uint32_t
venice_tlmm_restore_gpio18_val(uint32_t before, bool *out_changed)
{
	if ((before & 0x3cu) != 0x4u) {
		if (out_changed) *out_changed = true;
		return (before & ~0x3cu) | 0x4u;
	}
	if (out_changed) *out_changed = false;
	return before;
}

struct venice_wmi_pdev_stats_base {
	uint32_t stats_id;
	uint32_t num_pdev_stats;
	uint32_t pdev_id;
	int32_t  chan_nf;
	uint32_t tx_frame_count;
	uint32_t rx_frame_count;
	uint32_t rx_clear_count;
	uint32_t cycle_count;
	uint32_t phy_err_count;
	uint32_t chan_tx_pwr;
};

static inline bool
venice_wmi_parse_pdev_stats(const uint8_t *wmi, uint16_t wmi_len,
    struct venice_wmi_pdev_stats_base *out)
{
	if (!out) return false;
	memset(out, 0, sizeof(*out));
	if (!wmi || wmi_len < 12u) return false;
	if (!venice_wmi_is_stats_evt(venice_wmi_r32(wmi))) return false;
	uint16_t flen = venice_wmi_r16(wmi + 4u);
	uint32_t fixed_end = 8u + (uint32_t)flen;
	if (fixed_end + 4u > (uint32_t)wmi_len) return false;
	if (flen >= 4u) out->stats_id = venice_wmi_r32(wmi + 8u);
	if (flen >= 8u) out->num_pdev_stats = venice_wmi_r32(wmi + 12u);
	if (flen >= 32u) out->pdev_id = venice_wmi_r32(wmi + 36u);
	uint16_t dlen = venice_wmi_r16(wmi + fixed_end);
	uint32_t pay_off = fixed_end + 4u;
	if (dlen < 28u || pay_off + 28u > (uint32_t)wmi_len) return false;
	out->chan_nf = (int32_t)venice_wmi_r32(wmi + pay_off + 0u);
	out->tx_frame_count = venice_wmi_r32(wmi + pay_off + 4u);
	out->rx_frame_count = venice_wmi_r32(wmi + pay_off + 8u);
	out->rx_clear_count = venice_wmi_r32(wmi + pay_off + 12u);
	out->cycle_count = venice_wmi_r32(wmi + pay_off + 16u);
	out->phy_err_count = venice_wmi_r32(wmi + pay_off + 20u);
	out->chan_tx_pwr = venice_wmi_r32(wmi + pay_off + 24u);
	return true;
}

static inline uint32_t
venice_wmi_p146_effective(uint32_t p146, uint32_t p145, uint32_t p144, uint32_t p143, uint32_t p142)
{
	return p146 | (p145 & 0x7fu) | (p144 & 0x3fu) | (p143 & 0x1fu) | (p142 & 0x7u);
}

static inline bool
venice_wmi_ce2_should_yield(uint32_t ce2_drained, uint32_t *streak)
{
	if (!streak) return false;
	if (ce2_drained == 0u) {
		*streak = 0u;
		return false;
	}
	(*streak)++;
	if (*streak >= VENICE_WMI_P146_CE2_SPIN_MAX) {
		*streak = 0u;
		return true;
	}
	return false;
}

static inline bool
venice_wmi_p145_is_post_stats(bool *pre_pending, bool post_sent)
{
	if (pre_pending && *pre_pending) {
		*pre_pending = false;
		return false;
	}
	return post_sent;
}

static inline bool
venice_wmi_p146_dual_mac_payload(bool v135_dual_mac_cfg, bool p146_dualmac_dbs,
    bool v135_init_hm5_srex, uint32_t *out_scan, uint32_t *out_fwm)
{
	if (!v135_dual_mac_cfg && !p146_dualmac_dbs) {
		if (out_scan) *out_scan = 0u;
		if (out_fwm) *out_fwm = 0u;
		return false;
	}
	uint32_t val = (v135_init_hm5_srex || p146_dualmac_dbs) ? VENICE_WMI_DUAL_MAC_DBS_BIT : 0u;
	if (out_scan) *out_scan = val;
	if (out_fwm) *out_fwm = val;
	return true;
}

struct venice_fwlog_hist256 {
	uint32_t frames;
	uint32_t frames_pre;
	uint32_t frames_post;
	uint32_t records;
	uint32_t trunc_recs;
	uint32_t uniq_overflow;
	uint16_t n_slots;
	uint16_t pad;
	struct venice_fwlog_hist_entry slots[VENICE_WMI_P146_HIST_SLOTS];
};

struct venice_fwlog_recfull_entry {
	bool     captured;
	uint8_t  mod_id;
	uint16_t msg_id;
	uint32_t ts_ticks;
	uint8_t  plen;
	uint8_t  copy_len;
	uint8_t  pad[2];
	uint8_t  body[VENICE_WMI_P146_RECFULL_MAX_BYTES];
};

struct venice_fwlog_recfull_cap {
	struct venice_fwlog_recfull_entry items[VENICE_WMI_P146_RECFULL_TARGETS];
};

struct venice_fwlog_recfull2_entry {
	bool     captured;
	uint8_t  mod_id;
	uint16_t msg_id;
	uint32_t ts_ticks;
	uint32_t base_ts;
	uint8_t  plen;
	uint8_t  copy_len;
	uint8_t  pad[2];
	uint8_t  body[VENICE_WMI_P146_RECFULL_MAX_BYTES];
};

struct venice_fwlog_recfull2_cap {
	uint8_t counts[VENICE_WMI_P148_RECFULL2_TARGETS];
	struct venice_fwlog_recfull2_entry items[VENICE_WMI_P148_RECFULL2_TARGETS][VENICE_WMI_P148_RECFULL2_SAMPLES];
};

static inline uint32_t
venice_u32_hex_digits(uint32_t v)
{
	uint32_t d = 1u;
	while (v >= 0x10u) {
		v >>= 4;
		d++;
	}
	return d;
}

static inline uint32_t
venice_u32_dec_digits(uint32_t v)
{
	uint32_t d = 1u;
	while (v >= 10u) {
		v /= 10u;
		d++;
	}
	return d;
}

static inline bool
venice_wmi_extract_diag_base_ts(const uint8_t *wmi, uint16_t wmi_len,
    uint32_t *out_base_ts, uint32_t *out_dlen)
{
	if (out_base_ts) *out_base_ts = 0u;
	if (out_dlen) *out_dlen = 0u;
	if (!wmi || wmi_len < 8u) return false;
	if (venice_wmi_r32(wmi) != VENICE_WMI_EVT_DIAG_EVENT) return false;
	uint16_t tlv_len = venice_wmi_r16(wmi + 4u);
	uint32_t avail = (uint32_t)(wmi_len - 8u);
	uint32_t pay_len = (tlv_len > 0u && (uint32_t)tlv_len < avail) ? (uint32_t)tlv_len : avail;
	if (pay_len >= 24u && venice_wmi_r32(wmi + 8u) == 0u &&
	    venice_wmi_r32(wmi + 12u) == 0u && venice_wmi_r32(wmi + 16u) != 0u) {
		if (out_dlen) *out_dlen = pay_len - 24u;
		if (pay_len >= 40u) { /* 8 + 40 = 48 <= wmi_len */
			if (out_base_ts) *out_base_ts = venice_wmi_r32(wmi + 44u);
			return true;
		}
	} else if (out_dlen) {
		*out_dlen = pay_len;
	}
	return false;
}

static inline bool
venice_wmi_p148_dt_ms(bool have_f1, uint32_t f1_base_ts, bool have_cur,
    uint32_t base_ts, uint32_t *out_dt_ms)
{
	if (out_dt_ms) *out_dt_ms = 0u;
	if (!have_f1 || !have_cur) return false;
	if (base_ts < f1_base_ts) return false;
	if (out_dt_ms) {
		*out_dt_ms = (uint32_t)((base_ts - f1_base_ts) / VENICE_FWLOG_QTIMER_TICKS_PER_MS);
	}
	return true;
}

static inline bool
venice_wmi_p150_wall_ms_us(uint64_t now_us_val, uint64_t t0_us,
    uint32_t *out_w_ms, uint32_t *out_w_us)
{
	if (out_w_ms) *out_w_ms = 0u;
	if (out_w_us) *out_w_us = 0u;
	if (t0_us == 0ULL || now_us_val < t0_us) return false;
	uint64_t diff = now_us_val - t0_us;
	if (diff > 0xffffffffULL) return false;
	if (out_w_ms) *out_w_ms = (uint32_t)(diff / 1000ULL);
	if (out_w_us) *out_w_us = (uint32_t)diff;
	return true;
}

static inline bool
venice_wmi_p150_want_inithex(bool win_b, bool dt_ok, uint32_t fidx, uint32_t dt_ms,
    uint32_t *a1_cnt, uint32_t *a2_cnt, uint32_t *b_cnt, uint32_t *total_cnt)
{
	if (!dt_ok || !total_cnt || *total_cnt >= VENICE_WMI_P148_INITHEX_FRAMES_MAX) {
		return false;
	}
	if (win_b) {
		if (!b_cnt || *b_cnt >= VENICE_WMI_P150_WINB_MAX_FRAMES) return false;
		if (fidx >= VENICE_WMI_P150_WINB_MIN_F && fidx <= VENICE_WMI_P150_WINB_MAX_F &&
		    dt_ms >= VENICE_WMI_P150_WINB_MIN_MS && dt_ms <= VENICE_WMI_P150_WINB_MAX_MS) {
			(*b_cnt)++;
			(*total_cnt)++;
			return true;
		}
		return false;
	}
	if (!a1_cnt || !a2_cnt) return false;
	if (*a1_cnt < VENICE_WMI_P150_WINA1_MAX_FRAMES &&
	    fidx >= VENICE_WMI_P150_WINA1_MIN_F && fidx <= VENICE_WMI_P150_WINA1_MAX_F &&
	    dt_ms >= VENICE_WMI_P150_WINA1_MIN_MS && dt_ms <= VENICE_WMI_P150_WINA1_MAX_MS) {
		(*a1_cnt)++;
		(*total_cnt)++;
		return true;
	}
	if (*a2_cnt < VENICE_WMI_P150_WINA2_MAX_FRAMES &&
	    fidx >= VENICE_WMI_P150_WINA2_MIN_F && fidx <= VENICE_WMI_P150_WINA2_MAX_F &&
	    dt_ms >= VENICE_WMI_P150_WINA2_MIN_MS && dt_ms <= VENICE_WMI_P150_WINA2_MAX_MS) {
		(*a2_cnt)++;
		(*total_cnt)++;
		return true;
	}
	return false;
}

/* v151: win_sel 0=WinA (f=14..15,21..23), 1=WinB (f=29..31),
 *       2=WinC (f=2..7, [15,96]ms, max 6), 3=WinD (f=24..28, [156,172]ms, max 5). */
static inline bool
venice_wmi_p151_want_inithex(uint32_t win_sel, bool dt_ok, uint32_t fidx, uint32_t dt_ms,
    uint32_t *a1_cnt, uint32_t *a2_cnt, uint32_t *b_cnt,
    uint32_t *c_cnt, uint32_t *d_cnt, uint32_t *total_cnt)
{
	if (!dt_ok || !total_cnt) {
		return false;
	}
	if (win_sel == 0u || win_sel == 1u) {
		return venice_wmi_p150_want_inithex(win_sel == 1u, dt_ok, fidx, dt_ms,
		    a1_cnt, a2_cnt, b_cnt, total_cnt);
	}
	if (win_sel == 2u) {
		if (!c_cnt || *total_cnt >= VENICE_WMI_P151_INITHEX_WINC_MAX ||
		    *c_cnt >= VENICE_WMI_P151_WINC_MAX_FRAMES) {
			return false;
		}
		if (fidx >= VENICE_WMI_P151_WINC_MIN_F && fidx <= VENICE_WMI_P151_WINC_MAX_F &&
		    dt_ms >= VENICE_WMI_P151_WINC_MIN_MS && dt_ms <= VENICE_WMI_P151_WINC_MAX_MS) {
			(*c_cnt)++;
			(*total_cnt)++;
			return true;
		}
		return false;
	}
	if (win_sel == 3u) {
		if (!d_cnt || *total_cnt >= VENICE_WMI_P148_INITHEX_FRAMES_MAX ||
		    *d_cnt >= VENICE_WMI_P151_WIND_MAX_FRAMES) {
			return false;
		}
		if (fidx >= VENICE_WMI_P151_WIND_MIN_F && fidx <= VENICE_WMI_P151_WIND_MAX_F &&
		    dt_ms >= VENICE_WMI_P151_WIND_MIN_MS && dt_ms <= VENICE_WMI_P151_WIND_MAX_MS) {
			(*d_cnt)++;
			(*total_cnt)++;
			return true;
		}
		return false;
	}
	return false;
}

/* v153: Wrap-safe 19.2 MHz QTimer delta (modulo 2^32, ~223.7s range) for Window E. */
static inline bool
venice_wmi_p153_dt_ms_wrap(bool have_f1, uint32_t f1_base_ts, bool have_cur,
    uint32_t base_ts, uint32_t *out_dt_ms)
{
	if (out_dt_ms) *out_dt_ms = 0u;
	if (!have_f1 || !have_cur) return false;
	uint32_t diff = base_ts - f1_base_ts;
	if (out_dt_ms) {
		*out_dt_ms = diff / VENICE_FWLOG_QTIMER_TICKS_PER_MS;
	}
	return true;
}

/* v153: Window E selector, independent of !scan_sent and VENICE_WMI_P148_INITF_MAX.
 * Gates strictly on wrap-safe dt_ms in [650, 1050] ms, max 4 frames, skips duplicates. */
static inline bool
venice_wmi_p153_want_inithex_wine(bool enabled, bool dt_ok, bool already_dumped,
    uint32_t dt_ms, uint32_t *wine_cnt)
{
	if (!enabled || !dt_ok || already_dumped || !wine_cnt) return false;
	if (*wine_cnt >= VENICE_WMI_P153_WINE_MAX_FRAMES) return false;
	if (dt_ms < VENICE_WMI_P153_WINE_MIN_DT_MS ||
	    dt_ms > VENICE_WMI_P153_WINE_MAX_DT_MS) {
		return false;
	}
	(*wine_cnt)++;
	return true;
}

/* v151: In upstream qca-wifi-host-cmn, WMI_COEX_CONFIG_BTC_MODE is type 24 (0x18)
 * (0=TDD, 1=FDD, 2=HYBRID); type 0x0c stays 0 so TX_POWER is never altered. */
static inline uint32_t
venice_wmi_p151_coex_ext_arg0(uint32_t ctype, bool fdd_mode)
{
	return (fdd_mode && ctype == 0x18u) ? 1u : 0u;
}

static inline uint16_t
venice_fwlog_inithex_chunk_cap(uint32_t fidx, uint32_t dt_ms, uint16_t off,
    uint16_t wlen, uint16_t max_chunk)
{
	/* "VENICE-WIFI6-INITHEX: f=%u dt=%u off=%u len=%u wlen=%u hex=%s\n" */
	uint16_t clen = max_chunk;
	while (clen > 0u) {
		uint32_t line_bytes = 50u + venice_u32_dec_digits(fidx) +
		    venice_u32_dec_digits(dt_ms) + venice_u32_dec_digits((uint32_t)off) +
		    venice_u32_dec_digits((uint32_t)clen) +
		    venice_u32_dec_digits((uint32_t)wlen) + (uint32_t)clen * 2u;
		if (line_bytes <= VENICE_WMI_P148_LINE_MAX_BYTES) {
			return clen;
		}
		clen--;
	}
	return 0u;
}

static inline int
venice_fwlog_recfull2_target_idx(uint8_t mod_id, uint16_t msg_id)
{
	if (mod_id == 0x0bu && msg_id == 0x5fe0u) return 0; /* ResetPhyInputCommon */
	if (mod_id == 0x0bu && msg_id == 0x5fe1u) return 1; /* ResetPhyInputCommon */
	if (mod_id == 0x0bu && msg_id == 0x5fe2u) return 2; /* ResetPhyInputCommon */
	if (mod_id == 0x0bu && msg_id == 0x837fu) return 3; /* UpdateCalEnableFlag */
	if (mod_id == 0x0bu && msg_id == 0x8385u) return 4; /* UpdateCalEnableFlag */
	if (mod_id == 0x0du && msg_id == 0x08dbu) return 5; /* En Soft Abort */
	if (mod_id == 0x0bu && msg_id == 0x8232u) return 6; /* CTL_ENGINE */
	if (mod_id == 0x0bu && msg_id == 0x8233u) return 7; /* CTL_ENGINE */
	return -1;
}

static inline void
venice_fwlog_recfull2_maybe_capture(struct venice_fwlog_recfull2_cap *cap,
    uint8_t mod_id, uint16_t msg_id, uint32_t ts_ticks, uint32_t base_ts,
    const uint8_t *body, uint8_t plen)
{
	if (!cap) return;
	int idx = venice_fwlog_recfull2_target_idx(mod_id, msg_id);
	if (idx < 0) return;
	uint8_t slot = cap->counts[idx];
	if (slot >= VENICE_WMI_P148_RECFULL2_SAMPLES) return;
	struct venice_fwlog_recfull2_entry *e = &cap->items[idx][slot];
	memset(e, 0, sizeof(*e));
	e->captured = true;
	e->mod_id = mod_id;
	e->msg_id = msg_id;
	e->ts_ticks = ts_ticks;
	e->base_ts = base_ts;
	e->plen = plen;
	uint8_t clen = plen <= VENICE_WMI_P146_RECFULL_MAX_BYTES
	    ? plen : VENICE_WMI_P146_RECFULL_MAX_BYTES;
	e->copy_len = clen;
	if (body && clen > 0u) {
		memcpy(e->body, body, clen);
	}
	cap->counts[idx] = (uint8_t)(slot + 1u);
}

static inline uint8_t
venice_fwlog_recfull2_emit_cap(const struct venice_fwlog_recfull2_entry *e)
{
	if (!e) return 0u;
	uint8_t emit = e->copy_len <= VENICE_WMI_P146_RECFULL_MAX_BYTES
	    ? e->copy_len : VENICE_WMI_P146_RECFULL_MAX_BYTES;
	/* "VENICE-WIFI6-FWLOG-RECFULL2: id=%02x:%04x ts=0x%x base=0x%08x plen=%u len=%u hex=%s\n" */
	while (emit > 0u) {
		uint32_t line_bytes = 78u + venice_u32_hex_digits(e->ts_ticks) +
		    venice_u32_dec_digits((uint32_t)e->plen) +
		    venice_u32_dec_digits((uint32_t)emit) + (uint32_t)emit * 2u;
		if (line_bytes <= VENICE_WMI_P148_LINE_MAX_BYTES) {
			return emit;
		}
		emit--;
	}
	return 0u;
}

static inline int
venice_fwlog_recfull_target_idx(uint8_t mod_id, uint16_t msg_id)
{
	if (mod_id == 0x0du && msg_id == 0x6765u) return 0;
	if (mod_id == 0x0bu && msg_id == 0x5609u) return 1;
	if (mod_id == 0x0du && msg_id == 0x565du) return 2;
	if (mod_id == 0x0du && msg_id == 0x6c9du) return 3;
	if (mod_id == 0x0bu && msg_id == 0x848cu) return 4;
	if (mod_id == 0x0bu && msg_id == 0x8234u) return 5;
	return -1;
}

static inline void
venice_fwlog_recfull_maybe_capture(struct venice_fwlog_recfull_cap *cap,
    uint8_t mod_id, uint16_t msg_id, uint32_t ts_ticks,
    const uint8_t *body, uint8_t plen)
{
	if (!cap) return;
	int idx = venice_fwlog_recfull_target_idx(mod_id, msg_id);
	if (idx < 0 || cap->items[idx].captured) return;
	struct venice_fwlog_recfull_entry *e = &cap->items[idx];
	memset(e, 0, sizeof(*e));
	e->captured = true;
	e->mod_id = mod_id;
	e->msg_id = msg_id;
	e->ts_ticks = ts_ticks;
	e->plen = plen;
	uint8_t clen = plen <= VENICE_WMI_P146_RECFULL_MAX_BYTES
	    ? plen : VENICE_WMI_P146_RECFULL_MAX_BYTES;
	e->copy_len = clen;
	if (body && clen > 0u) {
		memcpy(e->body, body, clen);
	}
}

#include "venice_fig_mci.h"
#include "venice_fig_rxwatch.h"
#include "venice_fig_cfgtrace.h"

#include "venice_fig_rxphase.h"
struct venice_fwlog_hist_sink {
	struct venice_rxphase *rxphase;
	struct venice_fig_mci *mci;
	struct venice_rxwatch *watch;
	struct venice_cfgtrace *cfgtrace;
	uint32_t *frames;
	uint32_t *frames_pre;
	uint32_t *frames_post;
	uint32_t *records;
	uint32_t *trunc_recs;
	uint32_t *uniq_overflow;
	uint16_t *n_slots;
	uint16_t  max_slots;
	struct venice_fwlog_hist_entry *slots;
};

static inline void
venice_fwlog_hist256_sink(struct venice_fwlog_hist256 *h, struct venice_fwlog_hist_sink *out)
{
	if (!out) return;
	memset(out, 0, sizeof(*out));
	if (!h) return;
	out->frames = &h->frames;
	out->frames_pre = &h->frames_pre;
	out->frames_post = &h->frames_post;
	out->records = &h->records;
	out->trunc_recs = &h->trunc_recs;
	out->uniq_overflow = &h->uniq_overflow;
	out->n_slots = &h->n_slots;
	out->max_slots = VENICE_WMI_P146_HIST_SLOTS;
	out->slots = h->slots;
}

static inline bool
venice_fwlog_v2_parse_frame_sink_ex(const uint8_t *wmi, uint16_t wmi_len,
    const struct venice_fwlog_hist_sink *sink, struct venice_fwlog_recfull_cap *recfull,
    struct venice_fwlog_recfull2_cap *recfull2, uint32_t frame_base_ts,
    bool post_scan, uint16_t *out_start_off, uint32_t *out_nrec, uint32_t *out_trunc)
{
	if (out_start_off) *out_start_off = 0u;
	if (out_nrec) *out_nrec = 0u;
	if (out_trunc) *out_trunc = 0u;
	if (!wmi || wmi_len < 8u) return false;
	if (venice_wmi_r32(wmi) != VENICE_WMI_EVT_DIAG_EVENT) return false;

	if (sink && sink->frames) {
		if (*sink->frames < UINT32_MAX) (*sink->frames)++;
		if (post_scan) {
			if (sink->frames_post && *sink->frames_post < UINT32_MAX) (*sink->frames_post)++;
		} else {
			if (sink->frames_pre && *sink->frames_pre < UINT32_MAX) (*sink->frames_pre)++;
		}
	}

	uint16_t tlv_len = venice_wmi_r16(wmi + 4u);
	uint32_t avail = (uint32_t)(wmi_len - 8u);
	uint32_t pay_len = (tlv_len > 0u && (uint32_t)tlv_len < avail) ? (uint32_t)tlv_len : avail;
	uint32_t pay_end = 8u + pay_len;

	struct venice_fig_mci *mci = venice_fig_mci_frame(sink ? sink->mci : NULL,
	    wmi, pay_end, wmi_len);
	if (sink && sink->rxphase) {
		if (mci) sink->rxphase->frames++;
		else sink->rxphase->missed++;
	}
	uint32_t start = pay_end;
	if (pay_end >= 60u && venice_wmi_r32(wmi + 48u) == VENICE_FWLOG_V2_REC_MAGIC) {
		start = 48u;
	} else if (pay_end >= 64u && venice_wmi_r32(wmi + 52u) == VENICE_FWLOG_V2_REC_MAGIC) {
		start = 52u;
	} else {
		uint32_t scan_from = (pay_len >= 24u && venice_wmi_r32(wmi + 8u) == 0u &&
		    venice_wmi_r32(wmi + 12u) == 0u && venice_wmi_r32(wmi + 16u) != 0u) ? 32u : 8u;
		for (uint32_t p = scan_from; p <= pay_end && pay_end - p >= 12u; p += 4u) {
			if (venice_wmi_r32(wmi + p) == VENICE_FWLOG_V2_REC_MAGIC) {
				start = p;
				break;
			}
		}
	}
	if (start >= pay_end) return false;
	if (out_start_off) *out_start_off = (uint16_t)start;
	struct venice_p184 *p184 = mci ? mci->p184 : NULL;
	uint8_t p184_phase = (p184 && mci->p184_tail) ? 2u : (post_scan ? 1u : 0u);
	if (p184 && !venice_p184_frame(p184, p184_phase, wmi, wmi_len, start, frame_base_ts))
		p184 = NULL;

	uint32_t off = start;
	uint32_t nrec = 0u, trunc = 0u;
	for (uint32_t iter = 0u;
	     iter < VENICE_WMI_P144_REC_MAX_ITERS && off <= pay_end && pay_end - off >= 12u;
	     iter++) {
		if (venice_wmi_r32(wmi + off) == VENICE_FWLOG_V2_REC_MAGIC) {
			uint32_t ts_ticks = venice_wmi_r32(wmi + off + 4u);
			uint8_t plen = wmi[off + 8u];
			uint8_t mod_id = wmi[off + 9u];
			uint16_t msg_id = venice_wmi_r16(wmi + off + 10u);
			uint32_t rem = pay_end - (off + 12u);
			if ((uint32_t)plen > rem) {
				trunc++;
				break;
			}
			nrec++;
			if (mci) {
				venice_fig_mci_record(mci, msg_id, wmi + off + 12u, plen);
				if (p184) venice_p184_record(p184, p184_phase, frame_base_ts + ts_ticks,
				    mod_id, msg_id, wmi + off + 12u, plen);
				if (sink->rxphase) venice_rxphase_record(sink->rxphase,
				    frame_base_ts + ts_ticks, msg_id, wmi + off + 12u, plen);
				if (sink->watch)
					venice_rxwatch_record(sink->watch, msg_id, wmi + off + 12u, plen);
				if (sink->cfgtrace)
					venice_cfgtrace_record(sink->cfgtrace, frame_base_ts + ts_ticks,
					    msg_id, wmi + off + 12u, plen);
			}
			if (recfull) {
				venice_fwlog_recfull_maybe_capture(recfull, mod_id, msg_id,
				    ts_ticks, wmi + off + 12u, plen);
			}
			if (recfull2) {
				venice_fwlog_recfull2_maybe_capture(recfull2, mod_id, msg_id,
				    ts_ticks, frame_base_ts, wmi + off + 12u, plen);
			}
			if (sink && sink->slots) {
				uint32_t fargs[VENICE_WMI_P145_HIST_ARGS_MAX];
				uint8_t nargs = (uint8_t)((plen / 4u) < VENICE_WMI_P145_HIST_ARGS_MAX
				    ? (plen / 4u) : VENICE_WMI_P145_HIST_ARGS_MAX);
				for (uint8_t ai = 0u; ai < nargs; ai++) {
					fargs[ai] = venice_wmi_r32(wmi + off + 12u + (uint32_t)ai * 4u);
				}
				venice_fwlog_hist_add_slots_ex(sink->slots, sink->max_slots,
				    sink->n_slots, sink->uniq_overflow, mod_id, msg_id,
				    ts_ticks, plen, fargs, nargs);
			}
			uint32_t step = 12u + (uint32_t)plen;
			off += step;
			/* Allow optional 4-byte alignment padding after non-aligned payloads. */
			uint32_t pad = (4u - ((uint32_t)plen & 3u)) & 3u;
			if (pad != 0u && off <= pay_end && pay_end - off >= pad + 4u &&
			    venice_wmi_r32(wmi + off) != VENICE_FWLOG_V2_REC_MAGIC &&
			    venice_wmi_r32(wmi + off + pad) == VENICE_FWLOG_V2_REC_MAGIC) {
				off += pad;
			}
		} else {
			/* Skip zero padding or embedded sub-headers safely in 4-byte steps. */
			uint32_t adv = (off & 3u) != 0u ? (4u - (off & 3u)) : 4u;
			if (adv > pay_end - off) break;
			off += adv;
			if (off <= pay_end && pay_end - off >= 12u &&
			    venice_wmi_r32(wmi + off) == VENICE_FWLOG_V2_REC_MAGIC) {
				uint8_t rlen = wmi[off + 8u];
				if ((rlen & 3u) != 0u || (uint32_t)rlen > pay_end - (off + 12u)) {
					/* Reject misaligned/implausible false magic during resync. */
					if (4u > pay_end - off) break;
					off += 4u;
				}
			}
		}
	}
	if (sink && sink->rxphase && mci && (trunc || !nrec ||
	    (off < pay_end && pay_end - off >= 12u))) sink->rxphase->corrupt++;
	if (sink && sink->records) {
		if (*sink->records <= UINT32_MAX - nrec) *sink->records += nrec;
		else *sink->records = UINT32_MAX;
	}
	if (sink && sink->trunc_recs) {
		if (*sink->trunc_recs <= UINT32_MAX - trunc) *sink->trunc_recs += trunc;
		else *sink->trunc_recs = UINT32_MAX;
	}
	if (out_nrec) *out_nrec = nrec;
	if (out_trunc) *out_trunc = trunc;
	return (nrec > 0u || trunc > 0u);
}

#include "venice_fig_rxtail.h"

static inline bool
venice_fwlog_v2_parse_frame_sink(const uint8_t *wmi, uint16_t wmi_len,
    const struct venice_fwlog_hist_sink *sink, struct venice_fwlog_recfull_cap *recfull,
    bool post_scan, uint16_t *out_start_off, uint32_t *out_nrec, uint32_t *out_trunc)
{
	return venice_fwlog_v2_parse_frame_sink_ex(wmi, wmi_len, sink, recfull,
	    NULL, 0u, post_scan, out_start_off, out_nrec, out_trunc);
}

static inline bool
venice_fwlog_v2_parse_frame(const uint8_t *wmi, uint16_t wmi_len,
    struct venice_fwlog_hist *hist, bool post_scan,
    uint16_t *out_start_off, uint32_t *out_nrec, uint32_t *out_trunc)
{
	struct venice_fwlog_hist_sink sink;
	memset(&sink, 0, sizeof(sink));
	if (hist) {
		sink.frames = &hist->frames;
		sink.frames_pre = &hist->frames_pre;
		sink.frames_post = &hist->frames_post;
		sink.records = &hist->records;
		sink.trunc_recs = &hist->trunc_recs;
		sink.uniq_overflow = &hist->uniq_overflow;
		sink.n_slots = &hist->n_slots;
		sink.max_slots = VENICE_WMI_P144_HIST_SLOTS;
		sink.slots = hist->slots;
	}
	return venice_fwlog_v2_parse_frame_sink(wmi, wmi_len, hist ? &sink : NULL,
	    NULL, post_scan, out_start_off, out_nrec, out_trunc);
}

/* Secondary SMMU SMR/S2CR selection for SID 0xc0f (mask 0, qcom,cnss-direct-link). */
struct venice_dl_smr_plan {
	bool     found;
	bool     left_over;
	bool     conflict;
	uint32_t match;
	uint32_t old_smr;
	uint32_t old_s2cr;
	uint32_t conflict_slot;
	uint32_t conflict_smr;
};

static inline bool
venice_smmu_dl_plan_select(const uint32_t *smrs, const uint32_t *s2crs,
    uint32_t count, uint32_t primary_match, struct venice_dl_smr_plan *out)
{
	if (!out) return false;
	memset(out, 0, sizeof(*out));
	out->match = ~0u;
	out->conflict_slot = ~0u;
	if (!smrs || !s2crs || count == 0u) return false;

	const uint32_t sees = (1u << 31) | (VENICE_SMMU_DL_STREAM_MASK << 16) | VENICE_SMMU_DL_STREAM;
	uint32_t covering = ~0u;
	for (uint32_t n = 0u; n < count; n++) {
		uint32_t smr = smrs[n];
		uint32_t s2cr = s2crs[n];
		if ((smr >> 31) != 0u) {
			if ((((smr ^ VENICE_SMMU_DL_STREAM) &
			    ~((smr >> 16) | VENICE_SMMU_DL_STREAM_MASK)) & 0x7fffu) == 0u) {
				if (covering == ~0u) {
					covering = n;
					out->old_smr = smr;
					out->old_s2cr = s2cr;
				}
			}
		} else if (n != primary_match && out->match == ~0u && covering == ~0u) {
			out->match = n;
			out->old_smr = smr;
			out->old_s2cr = s2cr;
		}
	}
	if (covering != ~0u) {
		if (covering == primary_match || out->old_smr != sees) {
			out->conflict = true;
			out->conflict_slot = covering;
			out->conflict_smr = out->old_smr;
			out->match = ~0u;
			return false;
		}
		out->match = covering;
		out->left_over = true;
		out->found = true;
		return true;
	}
	if (out->match == ~0u) {
		return false;
	}
	out->found = true;
	return true;
}

static inline void
venice_smmu_dl_restore_vals(const struct venice_dl_smr_plan *p,
    uint32_t *out_smr, uint32_t *out_s2cr)
{
	if (!p) return;
	if (out_smr) *out_smr = p->left_over ? 0u : p->old_smr;
	if (out_s2cr) *out_s2cr = p->left_over ? (2u << 16) : p->old_s2cr;
}

struct venice_fwlog_ring_tail_summary {
	uint32_t nz_dwords;
	uint32_t max_nz_off;
	bool     has_body_nz;
	uint32_t excerpt_cnt;
	struct venice_fwlog_ring_excerpt excerpts[VENICE_WMI_P143_RING_EXCERPTS_MAX];
};

static inline void
venice_fwlog_ring_scan_tail_scratch(const uint8_t *ring, size_t ring_sz,
    struct venice_fwlog_ring_tail_summary *out,
    struct venice_fwlog_ring_excerpt *rev_scratch)
{
	if (!out) return;
	memset(out, 0, sizeof(*out));
	if (!ring || ring_sz == 0u || !rev_scratch) return;

	uint32_t nz = 0u;
	for (size_t off = 0u; off + 4u <= ring_sz; off += 4u) {
		uint32_t w = 0u;
		memcpy(&w, ring + off, sizeof(w));
		if (w != 0u) nz++;
	}
	out->nz_dwords = nz;

	if (ring_sz <= VENICE_WMI_P143_RING_HDR_BYTES) return;
	memset(rev_scratch, 0, sizeof(*rev_scratch) * VENICE_WMI_P143_RING_EXCERPTS_MAX);
	uint32_t cnt = 0u;
	size_t pos = ring_sz;
	while (pos > VENICE_WMI_P143_RING_HDR_BYTES) {
		size_t avail = pos - VENICE_WMI_P143_RING_HDR_BYTES;
		size_t chunk = avail >= VENICE_WMI_P143_RING_REC_BYTES
		    ? VENICE_WMI_P143_RING_REC_BYTES : avail;
		size_t off = pos - chunk;
		pos = off;
		size_t hi = chunk;
		for (size_t i = chunk; i > 0u; i--) {
			if (ring[off + i - 1u] != 0u) {
				hi = i - 1u;
				break;
			}
		}
		if (hi == chunk) continue;
		if (!out->has_body_nz) {
			out->has_body_nz = true;
			out->max_nz_off = (uint32_t)((off + hi) & ~(size_t)3u);
		}
		if (cnt < VENICE_WMI_P143_RING_EXCERPTS_MAX) {
			rev_scratch[cnt].off = (uint32_t)off;
			rev_scratch[cnt].len = (uint16_t)chunk;
			memset(rev_scratch[cnt].data, 0, sizeof(rev_scratch[cnt].data));
			memcpy(rev_scratch[cnt].data, ring + off, chunk);
			cnt++;
		} else {
			break;
		}
	}
	out->excerpt_cnt = cnt;
	for (uint32_t i = 0u; i < cnt; i++) {
		out->excerpts[i] = rev_scratch[cnt - 1u - i];
	}
}

static inline void
venice_fwlog_ring_scan_tail(const uint8_t *ring, size_t ring_sz,
    struct venice_fwlog_ring_tail_summary *out)
{
	struct venice_fwlog_ring_excerpt rev[VENICE_WMI_P143_RING_EXCERPTS_MAX];
	venice_fwlog_ring_scan_tail_scratch(ring, ring_sz, out, rev);
}

#endif /* VENICE_FIG_WMI_H */
