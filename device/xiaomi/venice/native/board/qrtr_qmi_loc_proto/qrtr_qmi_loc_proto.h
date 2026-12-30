/* SPDX-License-Identifier: APSL-2.0 */
/*
 * qrtr_qmi_loc_proto.h -- QRTR v1 + QMI LOC (service 0x10) codec & locationd
 * bridge record prototype for SM8950 ("venice").
 *
 * DTS evidence (inputs/xiaomi/dt/vendor_boot-0-merged.dts):
 *   - Modem GLINK/QRTR edge (L17765-17805):
 *       qcom,remote-pid  = <1> (MPSS)
 *       transport        = "smem"
 *       mboxes           = <ipcc_mproc@1106000 (0x230), client=2, signal=0>
 *       label            = "modem", qcom,glink-label = "mpss"
 *       qcom,modem_qrtr  = channel "IPCRTR" (intents: 0x800x5, 0x2000x3, 0x4400x2)
 *   - GPS memshare reservation (L17079-17086):
 *       qcom,client_gps  = client_name="gps", client-id=0, label="modem",
 *                          qcom,allocate-boot-time
 *   - MPSS reserved memory:
 *       mpss_region@89e00000     = 230 MiB (0x0e600000), no-map
 *       q6_mpss_dtb_region@98400000 = 512 KiB (0x80000), no-map
 *   - SMP2P modem: smem <0x1b3, 0x1ac>, ipcc client=2 signal=2
 *
 * Kernel FP/SIMD safety: all lat/lon/alt/speed/accuracy fields use integer
 * fixed-point scaling (1e-7 deg for lat/lon, mm for alt/acc, cm/s for speed).
 */
#ifndef QRTR_QMI_LOC_PROTO_H
#define QRTR_QMI_LOC_PROTO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* QRTR v1 protocol constants */
#define QRTR_TYPE_DATA          1u
#define QRTR_TYPE_BYE           2u
#define QRTR_TYPE_NEW_SERVER    4u
#define QRTR_TYPE_DEL_SERVER    5u
#define QRTR_TYPE_DEL_CLIENT    6u
#define QRTR_HDR_V1_BYTES       20u
#define QRTR_NODE_LOCAL         1u
#define QRTR_NODE_MODEM         0u
#define QRTR_PORT_CTRL          0xfffffffeu

/* QMI header + LOC service constants */
#define QMI_CTL_FLAG_REQ        0x00u
#define QMI_CTL_FLAG_RESP       0x02u
#define QMI_CTL_FLAG_IND        0x04u
#define QMI_HDR_BYTES           7u
#define QMI_TLV_HDR_BYTES       3u

#define QMI_LOC_SERVICE_ID      0x10u
#define QMI_LOC_REG_EVENTS_REQ  0x0021u
#define QMI_LOC_START_REQ       0x0022u
#define QMI_LOC_STOP_REQ        0x0023u
#define QMI_LOC_POS_REPORT_IND  0x0024u
#define QMI_LOC_SV_INFO_IND     0x0026u

/* Event mask bits for QMI_LOC_REG_EVENTS_REQ */
#define QMI_LOC_EVT_MASK_POS    (1u << 0)
#define QMI_LOC_EVT_MASK_SV     (1u << 1)
#define QMI_LOC_EVT_MASK_NMEA   (1u << 2)

/* QMI_LOC_POS_REPORT_IND TLVs (subset) */
#define QMI_LOC_TLV_SESSION_ID      0x01u
#define QMI_LOC_TLV_SESSION_STATUS  0x02u
#define QMI_LOC_TLV_LAT_E7          0x10u /* int32 deg * 1e7 (scaled bridge encoding) */
#define QMI_LOC_TLV_LON_E7          0x11u /* int32 deg * 1e7 */
#define QMI_LOC_TLV_HOR_UNC_MM      0x12u /* uint32 mm */
#define QMI_LOC_TLV_ALT_MM          0x13u /* int32 mm (MSL) */
#define QMI_LOC_TLV_SPEED_CMS       0x14u /* uint32 cm/s */
#define QMI_LOC_TLV_UTC_SEC         0x15u /* uint64 epoch sec */
#define QMI_LOC_TLV_SV_USED         0x16u /* uint8 count */

#define LOC_OK                  0
#define LOC_ERR_EINVAL          (-22)
#define LOC_ERR_NOSPC           (-28)
#define LOC_ERR_TRUNC           (-74)
#define LOC_ERR_BAD_HDR         (-71)

struct qrtr_hdr {
	uint32_t type;
	uint32_t src_node;
	uint32_t src_port;
	uint32_t confirm_rx;
	uint32_t size;
	uint32_t dst_node;
	uint32_t dst_port;
};

struct qmi_hdr {
	uint8_t  ctl_flag;
	uint16_t txn_id;
	uint16_t msg_id;
	uint16_t msg_len;
};

/* Kernel->locationd fixed-point bridge record (no FP/SIMD in kernel!) */
struct locationd_fix_record {
	uint32_t magic;            /* 'LOC1' = 0x31434f4c */
	uint8_t  session_id;
	uint8_t  session_status;   /* 0=SUCCESS, 1=IN_PROGRESS, 2=GENERAL_FAILURE */
	uint8_t  sv_used;
	uint8_t  flags;            /* bit0=lat/lon, bit1=alt, bit2=speed, bit3=utc */
	int32_t  lat_e7;           /* degrees * 10,000,000 */
	int32_t  lon_e7;           /* degrees * 10,000,000 */
	int32_t  alt_mm;           /* meters * 1000 */
	uint32_t hor_unc_mm;       /* meters * 1000 */
	uint32_t speed_cms;        /* m/s * 100 */
	uint64_t utc_sec;
};

#define LOCATIOND_FIX_MAGIC     0x31434f4cu
#define LOC_FIX_FLAG_LL         (1u << 0)
#define LOC_FIX_FLAG_ALT        (1u << 1)
#define LOC_FIX_FLAG_SPEED      (1u << 2)
#define LOC_FIX_FLAG_UTC        (1u << 3)

struct qrtr_ctrl_event {
	uint32_t cmd;
	uint32_t service;
	uint32_t instance;
	uint32_t node;
	uint32_t port;
};

struct loc_sv_summary {
	uint8_t  session_id;
	uint8_t  sv_total;
	uint8_t  sv_used;
	uint8_t  max_cn0_dbhz;
};

enum loc_bridge_state {
	LOC_ST_IDLE = 0,
	LOC_ST_SERVER_FOUND,
	LOC_ST_EVENTS_REG,
	LOC_ST_TRACKING,
	LOC_ST_STOPPED
};

struct loc_bridge_session {
	enum loc_bridge_state state;
	uint32_t modem_node;
	uint32_t modem_port;
	uint8_t  session_id;
	uint32_t fixes_valid;
	uint32_t fixes_rejected;
	struct locationd_fix_record last_fix;
};

int qrtr_encode_hdr(const struct qrtr_hdr *h, uint8_t *out, uint32_t cap);
int qrtr_decode_hdr(const uint8_t *in, uint32_t len, struct qrtr_hdr *out);
int qrtr_parse_ctrl_pkt(const uint8_t *in, uint32_t len, struct qrtr_ctrl_event *out);

int qmi_loc_build_reg_events(uint16_t txn_id, uint64_t evt_mask, uint8_t *out, uint32_t cap);
int qmi_loc_build_start(uint16_t txn_id, uint8_t session_id, uint32_t min_interval_ms,
                        uint8_t *out, uint32_t cap);
int qmi_loc_build_stop(uint16_t txn_id, uint8_t session_id, uint8_t *out, uint32_t cap);
int qmi_loc_build_pos_ind(uint16_t txn_id, const struct locationd_fix_record *rec,
                          uint8_t *out, uint32_t cap);
int qmi_loc_parse_pos_ind(const uint8_t *in, uint32_t len, struct locationd_fix_record *out);
int qmi_loc_parse_sv_info_ind(const uint8_t *in, uint32_t len, struct loc_sv_summary *out);

int loc_validate_fix_record(const struct locationd_fix_record *rec);
void loc_bridge_init(struct loc_bridge_session *bs, uint8_t session_id);
int loc_bridge_on_ctrl_pkt(struct loc_bridge_session *bs, const uint8_t *pkt, uint32_t len);
int loc_bridge_on_pos_ind(struct loc_bridge_session *bs, const uint8_t *ind, uint32_t len);

int loc_format_gpgga(const struct locationd_fix_record *rec, char *out, uint32_t cap);
int loc_format_gprmc(const struct locationd_fix_record *rec, char *out, uint32_t cap);

#ifdef __cplusplus
}
#endif

#endif /* QRTR_QMI_LOC_PROTO_H */
