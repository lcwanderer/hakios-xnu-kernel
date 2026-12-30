/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v206 join diagnostics & CE1 (HTT_T2H) drain helpers.
 * Pure inline helpers only (<stdbool.h>, <stddef.h>, <stdint.h>): zero MMIO,
 * zero sleep, zero libc/memcpy/memset, zero float/SIMD, zero logging, zero
 * SSID/passphrase/key/MAC bytes output.
 */
#ifndef VENICE_FIG_P206_H
#define VENICE_FIG_P206_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VENICE_P206_BHI_EXECENV_MISSION 2u
#define VENICE_P206_MHI_STATUS_SYSERR   0x00000004u

#define VENICE_P206_HTT_T2H_PEER_MAP    0x03u
#define VENICE_P206_HTT_T2H_PEER_UNMAP  0x04u
#define VENICE_P206_HTT_T2H_PEER_MAP_V2 0x1eu
#define VENICE_P206_HTT_T2H_PEER_MAP_V3 0x1fu

#define VENICE_P206_WMI_EVT_SCAN        0x3001u
#define VENICE_P206_WMI_EVT_SCAN_ALT    0x3002u
#define VENICE_P206_WMI_EVT_MGMT_RX_LO  0x7001u
#define VENICE_P206_WMI_EVT_FWLOG       0x1d011u

#define VENICE_P206_BSSID_FL_NONZERO    0x01u
#define VENICE_P206_BSSID_FL_MCAST      0x02u
#define VENICE_P206_BSSID_FL_LOCAL      0x04u

#define VENICE_P206_JEVT_LOG_MAX        24u
#define VENICE_P206_JHTT_LOG_MAX        16u
#define VENICE_P206_CE1_DRAIN_MAX       4u

static inline bool
venice_p206_bhi_fw_alive(uint32_t exec_env, uint32_t mhi_status)
{
	return exec_env == VENICE_P206_BHI_EXECENV_MISSION &&
	    (mhi_status & VENICE_P206_MHI_STATUS_SYSERR) == 0u;
}

static inline bool
venice_p206_htt_t2h_msg_type(const uint8_t *buf, uint16_t len,
    uint8_t *out_ep, uint8_t *out_type)
{
	if (!buf || len < 12u) return false;
	if (out_ep) *out_ep = buf[0];
	if (out_type) *out_type = buf[8];
	return true;
}

static inline bool
venice_p206_is_join_diag_wmi_evt(uint32_t wcmd)
{
	if (wcmd == 0u) return false;
	if (wcmd == VENICE_P206_WMI_EVT_SCAN || wcmd == VENICE_P206_WMI_EVT_SCAN_ALT) {
		return false;
	}
	if ((wcmd & 0xffffu) == VENICE_P206_WMI_EVT_MGMT_RX_LO) {
		return false;
	}
	if (wcmd == VENICE_P206_WMI_EVT_FWLOG) {
		return false;
	}
	return true;
}

static inline uint32_t
venice_p206_bssid_flags(const uint8_t bssid[6])
{
	if (!bssid) return 0u;
	uint8_t any = 0u;
	for (uint32_t i = 0u; i < 6u; i++) any |= bssid[i];
	if (any == 0u) return 0u;
	uint32_t fl = VENICE_P206_BSSID_FL_NONZERO;
	if ((bssid[0] & 0x01u) != 0u) fl |= VENICE_P206_BSSID_FL_MCAST;
	if ((bssid[0] & 0x02u) != 0u) fl |= VENICE_P206_BSSID_FL_LOCAL;
	return fl;
}

#endif /* VENICE_FIG_P206_H */
