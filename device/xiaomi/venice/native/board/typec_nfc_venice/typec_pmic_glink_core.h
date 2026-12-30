/* SPDX-License-Identifier: APSL-2.0 */
/*
 * SM8950 ("venice", Xiaomi 18 M261DB) PMIC GLINK / UCSI GLINK / Alt-Mode GLINK wire codec.
 *
 * Follows mainline Linux:
 *   - drivers/soc/qcom/pmic_glink.c (channel "PMIC_RTR_SOCCP_APPS" on SM8950 SOCCP)
 *   - drivers/usb/typec/ucsi/ucsi_glink.c (owner 0x800b / 32779)
 *   - drivers/soc/qcom/pmic_glink_altmode.c (owner 0x800c / 32780)
 *
 * Strictly freestanding, zero float/SIMD, zero dynamic allocation, bounds-checked LE wire codec.
 */
#ifndef HAKIOS_TYPEC_PMIC_GLINK_CORE_H
#define HAKIOS_TYPEC_PMIC_GLINK_CORE_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* ---- DT-verified SM8950 constants (vendor_boot-0-merged.dts) ---- */
#define VENICE_PMIC_GLINK_CHANNEL        "PMIC_RTR_SOCCP_APPS"
#define VENICE_PMIC_GLINK_LOG_CHANNEL    "PMIC_LOGS_SOCCP_APPS"
#define VENICE_SOCCP_REMOTE_PID          19u   /* qcom,remote-pid = <0x13> */

/* ---- pmic_glink header (12 bytes LE) ---- */
#define PMIC_GLINK_HDR_SIZE              12u
#define PMIC_GLINK_MAX_MSG_SIZE          256u

#define PMIC_GLINK_OWNER_BATTMGR         32778u /* 0x800a (ADSP channel) */
#define PMIC_GLINK_OWNER_UCSI            32779u /* 0x800b (SOCCP channel) */
#define PMIC_GLINK_OWNER_ALTMODE         32780u /* 0x800c (USBC_PAN / DP Alt-Mode) */

#define PMIC_GLINK_TYPE_REQ_RESP         1u
#define PMIC_GLINK_TYPE_NOTIFY           2u

/* UCSI GLINK opcodes (ucsi_qti_glink.ko / mainline ucsi_glink.c) */
#define UCSI_GLINK_OP_WRITE              0x10u
#define UCSI_GLINK_OP_READ               0x11u
#define UCSI_GLINK_OP_NOTIFY             0x12u
#define UCSI_GLINK_BUF_SIZE              48u

#define UCSI_GLINK_READ_RSP_SIZE         (PMIC_GLINK_HDR_SIZE + 4u + UCSI_GLINK_BUF_SIZE) /* 64 */
#define UCSI_GLINK_WRITE_REQ_SIZE        (PMIC_GLINK_HDR_SIZE + 4u + UCSI_GLINK_BUF_SIZE) /* 64 */
#define UCSI_GLINK_WRITE_RSP_SIZE        (PMIC_GLINK_HDR_SIZE + 4u)                       /* 16 */
#define UCSI_GLINK_NOTIFY_SIZE           (PMIC_GLINK_HDR_SIZE + 4u)                       /* 16 */
#define UCSI_GLINK_READ_REQ_SIZE         (PMIC_GLINK_HDR_SIZE)                            /* 12 */

/* Alt-Mode GLINK opcodes (pmic_glink_altmode.c / altmode-glink.ko) */
#define ALTMODE_GLINK_OP_PAN_ACK         0x10u
#define ALTMODE_GLINK_OP_PAN_EN          0x11u
#define ALTMODE_GLINK_OP_NOTIFY          0x10u
#define ALTMODE_GLINK_NOTIFY_MIN_SIZE    (PMIC_GLINK_HDR_SIZE + 16u) /* hdr + port + svid + mode + data */
#define ALTMODE_GLINK_ACK_SIZE           (PMIC_GLINK_HDR_SIZE + 4u)  /* hdr + port_index */
#define ALTMODE_GLINK_EN_SIZE            (PMIC_GLINK_HDR_SIZE + 8u)  /* hdr + port_index + enable */

/* Standard UCSI command IDs (UCSI 1.2 / 2.0 spec) */
#define UCSI_CMD_PPM_RESET               0x01u
#define UCSI_CMD_CANCEL                  0x02u
#define UCSI_CMD_CONNECTOR_RESET         0x03u
#define UCSI_CMD_ACK_CC_CI               0x04u
#define UCSI_CMD_SET_NOTIFICATION_ENABLE 0x05u
#define UCSI_CMD_GET_CAPABILITY          0x06u
#define UCSI_CMD_GET_CONNECTOR_CAP       0x07u
#define UCSI_CMD_SET_UOM                 0x08u
#define UCSI_CMD_SET_UOR                 0x09u
#define UCSI_CMD_SET_PDM                 0x0au
#define UCSI_CMD_SET_PDR                 0x0bu
#define UCSI_CMD_GET_ALTERNATE_MODES     0x0cu
#define UCSI_CMD_GET_CAM_SUPPORTED       0x0du
#define UCSI_CMD_GET_CURRENT_CAM         0x0eu
#define UCSI_CMD_SET_NEW_CAM             0x0fu
#define UCSI_CMD_GET_PDOS                0x10u
#define UCSI_CMD_GET_CABLE_PROPERTY      0x11u
#define UCSI_CMD_GET_CONNECTOR_STATUS    0x12u
#define UCSI_CMD_GET_ERROR_STATUS        0x13u

/* UCSI buffer offsets (48-byte UCSI register block) */
#define UCSI_OFF_VERSION                 0u   /* u16 */
#define UCSI_OFF_CCI                     4u   /* u32 */
#define UCSI_OFF_CONTROL                 8u   /* u64 */
#define UCSI_OFF_MESSAGE_IN              16u  /* 16 bytes */
#define UCSI_OFF_MESSAGE_OUT             32u  /* 16 bytes */

/* UCSI CCI bits */
#define UCSI_CCI_CONNECTOR(cci)          (((cci) >> 1) & 0x7fu)
#define UCSI_CCI_LENGTH(cci)             (((cci) >> 8) & 0xffu)
#define UCSI_CCI_NOT_SUPPORTED           (UINT32_C(1) << 25)
#define UCSI_CCI_CANCEL_COMPLETE         (UINT32_C(1) << 26)
#define UCSI_CCI_RESET_COMPLETE          (UINT32_C(1) << 27)
#define UCSI_CCI_BUSY                    (UINT32_C(1) << 28)
#define UCSI_CCI_ACK_COMPLETE            (UINT32_C(1) << 29)
#define UCSI_CCI_ERROR                   (UINT32_C(1) << 30)
#define UCSI_CCI_COMMAND_COMPLETE        (UINT32_C(1) << 31)

/* UCSI GET_CONNECTOR_STATUS (MESSAGE_IN) fields */
#define UCSI_CONSTAT_CHANGE_MASK         0xffffu
#define UCSI_CONSTAT_PWR_OPMODE(w0)      (((w0) >> 16) & 0x7u)
#define UCSI_CONSTAT_CONNECTED           (UINT32_C(1) << 19)
#define UCSI_CONSTAT_PWR_DIR             (UINT32_C(1) << 20) /* 0=sink/consumer, 1=source/provider */
#define UCSI_CONSTAT_PARTNER_FLAGS(w0)   (((w0) >> 21) & 0xffu)
#define UCSI_CONSTAT_PARTNER_TYPE(w0)    (((w0) >> 29) & 0x7u)

/* Partner types (UCSI Table 6-14) */
#define UCSI_PARTNER_NONE                0u
#define UCSI_PARTNER_DFP                 1u /* Host attached -> we are Device (UFP) */
#define UCSI_PARTNER_UFP                 2u /* Device attached -> we are Host (DFP) */
#define UCSI_PARTNER_CABLE_NO_UFP        3u
#define UCSI_PARTNER_CABLE_UFP           4u
#define UCSI_PARTNER_DEBUG_ACCESSORY     5u
#define UCSI_PARTNER_AUDIO_ACCESSORY     6u

/* Partner flags */
#define UCSI_PARTNER_FLAG_USB            0x01u
#define UCSI_PARTNER_FLAG_ALT_MODE       0x02u

/* Power opmodes */
#define UCSI_PWR_OPMODE_NONE             0u
#define UCSI_PWR_OPMODE_DEFAULT          1u
#define UCSI_PWR_OPMODE_BC               2u
#define UCSI_PWR_OPMODE_PD               3u
#define UCSI_PWR_OPMODE_TYPEC_1_5A       4u
#define UCSI_PWR_OPMODE_TYPEC_3_0A       5u

/* Alt-Mode SVIDs */
#define USB_TYPEC_DP_SID                 0xff01u

/* Error codes */
#define PGLINK_OK                        0
#define PGLINK_ERR_NULL                  (-1)
#define PGLINK_ERR_LEN                   (-2)
#define PGLINK_ERR_OWNER                 (-3)
#define PGLINK_ERR_TYPE                  (-4)
#define PGLINK_ERR_OPCODE                (-5)
#define PGLINK_ERR_PORT                  (-6)
#define PGLINK_ERR_REMOTE                (-7)

struct pmic_glink_hdr {
	uint32_t owner;
	uint32_t type;
	uint32_t opcode;
};

struct ucsi_connector_status {
	uint16_t change;
	uint8_t  pwr_opmode;
	bool     connected;
	bool     pwr_dir_source;
	uint8_t  partner_flags;
	uint8_t  partner_type;
	uint32_t rdo;
	uint8_t  bc_status;
};

struct altmode_glink_event {
	uint32_t port_index;
	uint16_t svid;
	uint8_t  orientation;   /* 0=none, 1=normal/CC1, 2=reverse/CC2 */
	uint8_t  mode;          /* 0=none/exit, 1=active */
	uint8_t  pin_assign;    /* DP pin assignment (C/D/E) */
	bool     hpd_state;
	bool     hpd_irq;
};

enum pmic_glink_msg_kind {
	PGLINK_MSG_INVALID = 0,
	PGLINK_MSG_UCSI_READ_RSP,
	PGLINK_MSG_UCSI_WRITE_RSP,
	PGLINK_MSG_UCSI_NOTIFY,
	PGLINK_MSG_ALTMODE_NOTIFY,
};

struct pmic_glink_decoded {
	enum pmic_glink_msg_kind kind;
	struct pmic_glink_hdr    hdr;
	uint32_t                 ret_code;
	uint32_t                 notify_mask;
	uint8_t                  ucsi_data[UCSI_GLINK_BUF_SIZE];
	struct altmode_glink_event altmode;
};

static inline uint16_t
pglink_get_le16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
pglink_get_le32(const uint8_t *p)
{
	return (uint32_t)p[0] |
	       ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static inline void
pglink_put_le16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static inline void
pglink_put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline void
pglink_put_le64(uint8_t *p, uint64_t v)
{
	pglink_put_le32(p, (uint32_t)(v & 0xffffffffu));
	pglink_put_le32(p + 4, (uint32_t)(v >> 32));
}

static inline void
pglink_encode_hdr(uint8_t *out, uint32_t owner, uint32_t type, uint32_t opcode)
{
	pglink_put_le32(out + 0, owner);
	pglink_put_le32(out + 4, type);
	pglink_put_le32(out + 8, opcode);
}

static inline int
pglink_encode_ucsi_read_req(uint8_t *out, size_t cap, size_t *out_len)
{
	if (out == NULL || out_len == NULL) {
		return PGLINK_ERR_NULL;
	}
	if (cap < UCSI_GLINK_READ_REQ_SIZE) {
		return PGLINK_ERR_LEN;
	}
	pglink_encode_hdr(out, PMIC_GLINK_OWNER_UCSI, PMIC_GLINK_TYPE_REQ_RESP, UCSI_GLINK_OP_READ);
	*out_len = UCSI_GLINK_READ_REQ_SIZE;
	return PGLINK_OK;
}

static inline int
pglink_encode_ucsi_write_req(uint8_t *out, size_t cap, uint64_t control,
    const uint8_t *msg_out, size_t msg_out_len, size_t *out_len)
{
	if (out == NULL || out_len == NULL) {
		return PGLINK_ERR_NULL;
	}
	if (msg_out_len > 16u || (msg_out_len > 0u && msg_out == NULL)) {
		return PGLINK_ERR_LEN;
	}
	if (cap < UCSI_GLINK_WRITE_REQ_SIZE) {
		return PGLINK_ERR_LEN;
	}
	for (size_t i = 0; i < UCSI_GLINK_WRITE_REQ_SIZE; i++) {
		out[i] = 0u;
	}
	pglink_encode_hdr(out, PMIC_GLINK_OWNER_UCSI, PMIC_GLINK_TYPE_REQ_RESP, UCSI_GLINK_OP_WRITE);
	/* data_len field (offset 12) = 48 bytes UCSI buffer */
	pglink_put_le32(out + 12, UCSI_GLINK_BUF_SIZE);
	pglink_put_le64(out + PMIC_GLINK_HDR_SIZE + 4u + UCSI_OFF_CONTROL, control);
	for (size_t i = 0; i < msg_out_len; i++) {
		out[PMIC_GLINK_HDR_SIZE + 4u + UCSI_OFF_MESSAGE_OUT + i] = msg_out[i];
	}
	*out_len = UCSI_GLINK_WRITE_REQ_SIZE;
	return PGLINK_OK;
}

static inline int
pglink_encode_altmode_ack(uint8_t *out, size_t cap, uint32_t port_index, size_t *out_len)
{
	if (out == NULL || out_len == NULL) {
		return PGLINK_ERR_NULL;
	}
	if (port_index != 0u) {
		return PGLINK_ERR_PORT;
	}
	if (cap < ALTMODE_GLINK_ACK_SIZE) {
		return PGLINK_ERR_LEN;
	}
	pglink_encode_hdr(out, PMIC_GLINK_OWNER_ALTMODE, PMIC_GLINK_TYPE_REQ_RESP, ALTMODE_GLINK_OP_PAN_ACK);
	pglink_put_le32(out + PMIC_GLINK_HDR_SIZE, port_index);
	*out_len = ALTMODE_GLINK_ACK_SIZE;
	return PGLINK_OK;
}

static inline int
pglink_encode_altmode_enable(uint8_t *out, size_t cap, uint32_t port_index, bool enable, size_t *out_len)
{
	if (out == NULL || out_len == NULL) {
		return PGLINK_ERR_NULL;
	}
	if (port_index != 0u) {
		return PGLINK_ERR_PORT;
	}
	if (cap < ALTMODE_GLINK_EN_SIZE) {
		return PGLINK_ERR_LEN;
	}
	pglink_encode_hdr(out, PMIC_GLINK_OWNER_ALTMODE, PMIC_GLINK_TYPE_REQ_RESP, ALTMODE_GLINK_OP_PAN_EN);
	pglink_put_le32(out + PMIC_GLINK_HDR_SIZE, port_index);
	pglink_put_le32(out + PMIC_GLINK_HDR_SIZE + 4u, enable ? 1u : 0u);
	*out_len = ALTMODE_GLINK_EN_SIZE;
	return PGLINK_OK;
}

static inline int
pglink_decode_msg(const uint8_t *buf, size_t len, struct pmic_glink_decoded *out)
{
	if (buf == NULL || out == NULL) {
		return PGLINK_ERR_NULL;
	}
	/* zero out */
	uint8_t *p = (uint8_t *)out;
	for (size_t i = 0; i < sizeof(*out); i++) {
		p[i] = 0u;
	}
	if (len < PMIC_GLINK_HDR_SIZE || len > PMIC_GLINK_MAX_MSG_SIZE) {
		return PGLINK_ERR_LEN;
	}

	out->hdr.owner = pglink_get_le32(buf + 0);
	out->hdr.type = pglink_get_le32(buf + 4);
	out->hdr.opcode = pglink_get_le32(buf + 8);

	if (out->hdr.owner == PMIC_GLINK_OWNER_UCSI) {
		if (out->hdr.type == PMIC_GLINK_TYPE_REQ_RESP && out->hdr.opcode == UCSI_GLINK_OP_READ) {
			if (len != UCSI_GLINK_READ_RSP_SIZE) {
				return PGLINK_ERR_LEN;
			}
			out->ret_code = pglink_get_le32(buf + 12);
			for (size_t i = 0; i < UCSI_GLINK_BUF_SIZE; i++) {
				out->ucsi_data[i] = buf[16u + i];
			}
			out->kind = PGLINK_MSG_UCSI_READ_RSP;
			return out->ret_code == 0u ? PGLINK_OK : PGLINK_ERR_REMOTE;
		}
		if (out->hdr.type == PMIC_GLINK_TYPE_REQ_RESP && out->hdr.opcode == UCSI_GLINK_OP_WRITE) {
			if (len != UCSI_GLINK_WRITE_RSP_SIZE) {
				return PGLINK_ERR_LEN;
			}
			out->ret_code = pglink_get_le32(buf + 12);
			out->kind = PGLINK_MSG_UCSI_WRITE_RSP;
			return out->ret_code == 0u ? PGLINK_OK : PGLINK_ERR_REMOTE;
		}
		if (out->hdr.type == PMIC_GLINK_TYPE_NOTIFY && out->hdr.opcode == UCSI_GLINK_OP_NOTIFY) {
			if (len != UCSI_GLINK_NOTIFY_SIZE) {
				return PGLINK_ERR_LEN;
			}
			out->notify_mask = pglink_get_le32(buf + 12);
			out->kind = PGLINK_MSG_UCSI_NOTIFY;
			return PGLINK_OK;
		}
		if (out->hdr.type != PMIC_GLINK_TYPE_REQ_RESP && out->hdr.type != PMIC_GLINK_TYPE_NOTIFY) {
			return PGLINK_ERR_TYPE;
		}
		return PGLINK_ERR_OPCODE;
	}

	if (out->hdr.owner == PMIC_GLINK_OWNER_ALTMODE) {
		if (out->hdr.type != PMIC_GLINK_TYPE_NOTIFY) {
			return PGLINK_ERR_TYPE;
		}
		if (out->hdr.opcode != ALTMODE_GLINK_OP_NOTIFY) {
			return PGLINK_ERR_OPCODE;
		}
		if (len < ALTMODE_GLINK_NOTIFY_MIN_SIZE) {
			return PGLINK_ERR_LEN;
		}
		uint32_t port = pglink_get_le32(buf + 12);
		if (port != 0u) {
			return PGLINK_ERR_PORT;
		}
		uint32_t svid = pglink_get_le32(buf + 16);
		uint32_t mode_word = pglink_get_le32(buf + 20);
		uint32_t data_word = pglink_get_le32(buf + 24);
		if (svid > 0xffffu) {
			return PGLINK_ERR_LEN;
		}
		uint8_t orient = (uint8_t)(mode_word & 0x3u);
		if (orient > 2u) {
			return PGLINK_ERR_TYPE;
		}
		out->altmode.port_index = port;
		out->altmode.svid = (uint16_t)svid;
		out->altmode.orientation = orient;
		out->altmode.mode = (uint8_t)((mode_word >> 8) & 0xffu);
		out->altmode.pin_assign = (uint8_t)(data_word & 0xffu);
		out->altmode.hpd_state = ((data_word >> 8) & 0x1u) != 0u;
		out->altmode.hpd_irq = ((data_word >> 9) & 0x1u) != 0u;
		out->kind = PGLINK_MSG_ALTMODE_NOTIFY;
		return PGLINK_OK;
	}

	return PGLINK_ERR_OWNER;
}

static inline int
ucsi_parse_connector_status(const uint8_t *msg_in, size_t len, struct ucsi_connector_status *st)
{
	if (msg_in == NULL || st == NULL) {
		return PGLINK_ERR_NULL;
	}
	if (len < 9u) {
		return PGLINK_ERR_LEN;
	}
	uint32_t w0 = pglink_get_le32(msg_in + 0);
	uint32_t rdo = pglink_get_le32(msg_in + 4);
	uint8_t b8 = msg_in[8];
	uint8_t ptype = (uint8_t)UCSI_CONSTAT_PARTNER_TYPE(w0);
	if (ptype > UCSI_PARTNER_AUDIO_ACCESSORY) {
		return PGLINK_ERR_TYPE;
	}
	st->change = (uint16_t)(w0 & UCSI_CONSTAT_CHANGE_MASK);
	st->pwr_opmode = (uint8_t)UCSI_CONSTAT_PWR_OPMODE(w0);
	st->connected = (w0 & UCSI_CONSTAT_CONNECTED) != 0u;
	st->pwr_dir_source = (w0 & UCSI_CONSTAT_PWR_DIR) != 0u;
	st->partner_flags = (uint8_t)UCSI_CONSTAT_PARTNER_FLAGS(w0);
	st->partner_type = ptype;
	st->rdo = rdo;
	st->bc_status = (uint8_t)(b8 & 0x3u);
	return PGLINK_OK;
}

#endif /* HAKIOS_TYPEC_PMIC_GLINK_CORE_H */
