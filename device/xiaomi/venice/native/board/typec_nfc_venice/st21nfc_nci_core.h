/* SPDX-License-Identifier: APSL-2.0 */
/*
 * SM8950 ("venice", Xiaomi 18 M261DB) ST21NFC standard NFC Forum NCI 2.0 protocol codec,
 * initialization state machine, NDEF Type 2 / Type 4 tag parser, and clean quiesce/standby.
 *
 * DT-verified hardware (vendor_boot-0-merged.dts):
 *   - st21nfc@08 ("st,st21nfc") on qupv3_id_4 (geniqup@1ac0000) / i2c21@1a88000 (1 MHz)
 *   - GIC ESPI 922 (0x39a), GCC se clk 0x90, pins gpio32=SDA, gpio33=SCL
 *   - reset-gpios = tlmm 34 (0x22), clkreq-gpios = tlmm 35 (0x23), irq-gpios = tlmm 61 (0x3d)
 *   - Companion st54spi_gpio: gpio-power_nreset = tlmm 124 (0x7c)
 *
 * Follows mainline Linux drivers/nfc/st-nci/ (NFC Forum NCI 2.0 specification).
 * Strictly freestanding, zero float/SIMD, zero dynamic allocation, bounds-checked.
 */
#ifndef HAKIOS_ST21NFC_NCI_CORE_H
#define HAKIOS_ST21NFC_NCI_CORE_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* ---- DT-verified ST21NFC hardware constants ---- */
#define VENICE_ST21NFC_I2C_BUS_BASE      UINT64_C(0x01a88000) /* i2c21 / qupv3_id_4 */
#define VENICE_ST21NFC_I2C_ADDR          0x08u
#define VENICE_ST21NFC_BUS_HZ            1000000u             /* clock-frequency = <0xf4240> */
#define VENICE_ST21NFC_GIC_ESPI          922u                 /* 0x39a */
#define VENICE_ST21NFC_GPIO_RESET        34u                  /* 0x22 */
#define VENICE_ST21NFC_GPIO_CLKREQ       35u                  /* 0x23 */
#define VENICE_ST21NFC_GPIO_IRQ          61u                  /* 0x3d */
#define VENICE_ST54SPI_GPIO_POWER_NRESET 124u                 /* 0x7c */

/* ---- NCI 2.0 packet format ---- */
#define NCI_HDR_SIZE                     3u
#define NCI_MAX_PAYLOAD_LEN              255u
#define NCI_MAX_CTRL_PACKET_SIZE         (NCI_HDR_SIZE + NCI_MAX_PAYLOAD_LEN)
#define NCI_REASM_MAX_SIZE               512u

#define NCI_MT_DATA                      0x0u
#define NCI_MT_CMD                       0x1u
#define NCI_MT_RSP                       0x2u
#define NCI_MT_NTF                       0x3u

#define NCI_PBF_LAST                     0x0u
#define NCI_PBF_SEGMENTED                0x1u

#define NCI_GID_CORE                     0x0u
#define NCI_GID_RF                       0x1u
#define NCI_GID_NFCEE                    0x2u
#define NCI_GID_PROP                     0xfu

/* CORE OIDs */
#define NCI_OID_CORE_RESET               0x00u
#define NCI_OID_CORE_INIT                0x01u
#define NCI_OID_CORE_SET_CONFIG          0x02u
#define NCI_OID_CORE_GET_CONFIG          0x03u
#define NCI_OID_CORE_CONN_CREDITS_NTF    0x06u
#define NCI_OID_CORE_GENERIC_ERR_NTF     0x07u

/* RF OIDs */
#define NCI_OID_RF_DISCOVER_MAP          0x00u
#define NCI_OID_RF_DISCOVER              0x03u
#define NCI_OID_RF_DISCOVER_SELECT       0x04u
#define NCI_OID_RF_INTF_ACTIVATED_NTF    0x05u
#define NCI_OID_RF_DEACTIVATE            0x06u

/* NCI status codes */
#define NCI_STATUS_OK                    0x00u
#define NCI_STATUS_REJECTED              0x01u
#define NCI_STATUS_INVALID_PARAM         0x09u

/* NCI RF protocols & interfaces */
#define NCI_RF_PROTO_UNDETERMINED        0x00u
#define NCI_RF_PROTO_T1T                 0x01u
#define NCI_RF_PROTO_T2T                 0x02u
#define NCI_RF_PROTO_T3T                 0x03u
#define NCI_RF_PROTO_ISODEP              0x04u /* Type 4 Tag */
#define NCI_RF_PROTO_NFCDEP              0x05u

#define NCI_RF_INTF_FRAME                0x01u
#define NCI_RF_INTF_ISODEP               0x02u
#define NCI_RF_INTF_NFCDEP               0x03u

#define NCI_RF_MODE_POLL_A               0x00u
#define NCI_RF_MODE_POLL_B               0x01u
#define NCI_RF_MODE_POLL_F               0x02u
#define NCI_RF_MODE_POLL_V               0x06u

#define NCI_DEACTIVATE_IDLE              0x00u
#define NCI_DEACTIVATE_SLEEP             0x01u

/* Error codes */
#define NCI_OK                           0
#define NCI_MORE_FRAGMENTS               1
#define NCI_ERR_NULL                     (-1)
#define NCI_ERR_LEN                      (-2)
#define NCI_ERR_HEADER                   (-3)
#define NCI_ERR_OVERFLOW                 (-4)
#define NCI_ERR_SEQ                      (-5)
#define NCI_ERR_STATUS                   (-6)
#define NCI_ERR_STATE                    (-7)
#define NCI_ERR_FORMAT                   (-8)

struct nci_packet {
	uint8_t  mt;
	uint8_t  pbf;
	uint8_t  gid;
	uint8_t  oid;
	uint8_t  conn_id;
	uint8_t  len;
	const uint8_t *payload;
};

struct nci_reasm {
	bool     in_progress;
	uint8_t  mt;
	uint8_t  gid;
	uint8_t  oid;
	uint8_t  conn_id;
	size_t   len;
	uint8_t  buf[NCI_REASM_MAX_SIZE];
};

enum st21nfc_state {
	ST21NFC_STATE_OFF = 0,
	ST21NFC_STATE_RESET_WAIT_RSP,
	ST21NFC_STATE_RESET_WAIT_NTF,
	ST21NFC_STATE_INIT_READY,
	ST21NFC_STATE_INIT_WAIT_RSP,
	ST21NFC_STATE_DISCOVER_MAP_READY,
	ST21NFC_STATE_DISCOVER_MAP_WAIT_RSP,
	ST21NFC_STATE_DISCOVER_READY,
	ST21NFC_STATE_DISCOVER_WAIT_RSP,
	ST21NFC_STATE_DISCOVERING,
	ST21NFC_STATE_TAG_ACTIVE,
	ST21NFC_STATE_QUIESCING,
	ST21NFC_STATE_STANDBY,
	ST21NFC_STATE_ERROR,
};

struct st21nfc_tag_info {
	bool     present;
	uint8_t  rf_disc_id;
	uint8_t  rf_interface;
	uint8_t  rf_protocol;
	uint8_t  rf_mode;
	uint8_t  uid_len;
	uint8_t  uid[10];
};

struct st21nfc_ctx {
	enum st21nfc_state      state;
	uint8_t                 nci_version;
	uint8_t                 max_ctrl_pkt_len;
	uint8_t                 num_rf_interfaces;
	uint8_t                 last_status;
	bool                    reset_gpio_high;
	bool                    clkreq_enabled;
	struct nci_reasm        reasm;
	struct st21nfc_tag_info tag;
	uint32_t                tx_cmds;
	uint32_t                rx_rsps;
	uint32_t                rx_ntfs;
	uint32_t                errors;
};

/* ---- NDEF parser output ---- */
#define NDEF_TNF_EMPTY                   0x00u
#define NDEF_TNF_WELL_KNOWN              0x01u
#define NDEF_TNF_MIME                    0x02u
#define NDEF_TNF_ABSOLUTE_URI            0x03u
#define NDEF_TNF_EXTERNAL                0x04u
#define NDEF_TNF_UNKNOWN                 0x05u
#define NDEF_TNF_UNCHANGED               0x06u

#define NDEF_MAX_TYPE_LEN                32u
#define NDEF_MAX_ID_LEN                  32u
#define NDEF_MAX_PAYLOAD_LEN             256u
#define NDEF_MAX_RECORDS                 8u

struct ndef_record {
	uint8_t  tnf;
	bool     mb;
	bool     me;
	bool     cf;
	bool     sr;
	bool     il;
	uint8_t  type_len;
	uint8_t  type[NDEF_MAX_TYPE_LEN];
	uint8_t  id_len;
	uint8_t  id[NDEF_MAX_ID_LEN];
	uint32_t payload_len;
	uint8_t  payload[NDEF_MAX_PAYLOAD_LEN];
};

/* ---- Low-level NCI 2.0 wire encode/decode ---- */
static inline int
nci_encode_pkt(uint8_t mt, uint8_t pbf, uint8_t gid, uint8_t oid,
    const uint8_t *payload, size_t payload_len,
    uint8_t *out, size_t out_cap, size_t *out_len)
{
	if (out == NULL || out_len == NULL) {
		return NCI_ERR_NULL;
	}
	if (mt > 0x3u || pbf > 0x1u || gid > 0xfu || oid > 0x3fu) {
		return NCI_ERR_HEADER;
	}
	if (payload_len > NCI_MAX_PAYLOAD_LEN) {
		return NCI_ERR_LEN;
	}
	if (payload_len > 0u && payload == NULL) {
		return NCI_ERR_NULL;
	}
	if (out_cap < NCI_HDR_SIZE + payload_len) {
		return NCI_ERR_OVERFLOW;
	}

	out[0] = (uint8_t)(((mt & 0x7u) << 5) | ((pbf & 0x1u) << 4) | (gid & 0xfu));
	out[1] = (uint8_t)(oid & 0x3fu);
	out[2] = (uint8_t)payload_len;
	for (size_t i = 0; i < payload_len; i++) {
		out[NCI_HDR_SIZE + i] = payload[i];
	}
	*out_len = NCI_HDR_SIZE + payload_len;
	return NCI_OK;
}

static inline int
nci_decode_pkt(const uint8_t *buf, size_t len, struct nci_packet *pkt)
{
	if (buf == NULL || pkt == NULL) {
		return NCI_ERR_NULL;
	}
	if (len < NCI_HDR_SIZE) {
		return NCI_ERR_LEN;
	}
	uint8_t plen = buf[2];
	if (len != NCI_HDR_SIZE + (size_t)plen) {
		return NCI_ERR_LEN;
	}

	uint8_t mt = (uint8_t)((buf[0] >> 5) & 0x7u);
	if (mt > NCI_MT_NTF) {
		return NCI_ERR_HEADER;
	}

	pkt->mt = mt;
	pkt->pbf = (uint8_t)((buf[0] >> 4) & 0x1u);
	if (mt == NCI_MT_DATA) {
		pkt->conn_id = (uint8_t)(buf[0] & 0xfu);
		pkt->gid = 0u;
		pkt->oid = 0u;
		if (buf[1] != 0u) {
			return NCI_ERR_HEADER; /* RFU must be 0 in NCI 2.0 */
		}
	} else {
		pkt->gid = (uint8_t)(buf[0] & 0xfu);
		pkt->oid = (uint8_t)(buf[1] & 0x3fu);
		pkt->conn_id = 0u;
		if ((buf[1] & 0xc0u) != 0u) {
			return NCI_ERR_HEADER; /* RFU bits [7:6] must be 0 */
		}
	}
	pkt->len = plen;
	pkt->payload = plen > 0u ? (buf + NCI_HDR_SIZE) : NULL;
	return NCI_OK;
}

static inline void
nci_reasm_reset(struct nci_reasm *r)
{
	r->in_progress = false;
	r->mt = 0u;
	r->gid = 0u;
	r->oid = 0u;
	r->conn_id = 0u;
	r->len = 0u;
}

static inline int
nci_reasm_feed(struct nci_reasm *r, const struct nci_packet *pkt,
    const uint8_t **out_buf, size_t *out_len)
{
	if (r == NULL || pkt == NULL || out_buf == NULL || out_len == NULL) {
		return NCI_ERR_NULL;
	}

	if (!r->in_progress) {
		r->mt = pkt->mt;
		r->gid = pkt->gid;
		r->oid = pkt->oid;
		r->conn_id = pkt->conn_id;
		r->len = 0u;
		if (pkt->pbf == NCI_PBF_SEGMENTED) {
			r->in_progress = true;
		}
	} else {
		/* Segment continuation must match message identity */
		if (pkt->mt != r->mt || pkt->gid != r->gid ||
		    pkt->oid != r->oid || pkt->conn_id != r->conn_id) {
			nci_reasm_reset(r);
			return NCI_ERR_SEQ;
		}
	}

	if ((size_t)pkt->len > NCI_REASM_MAX_SIZE - r->len) {
		nci_reasm_reset(r);
		return NCI_ERR_OVERFLOW;
	}
	for (size_t i = 0; i < (size_t)pkt->len; i++) {
		r->buf[r->len + i] = pkt->payload[i];
	}
	r->len += (size_t)pkt->len;

	if (pkt->pbf == NCI_PBF_SEGMENTED) {
		return NCI_MORE_FRAGMENTS;
	}

	*out_buf = r->buf;
	*out_len = r->len;
	r->in_progress = false;
	return NCI_OK;
}

/* ---- ST21NFC init / discover / quiesce command builders ---- */
static inline void
st21nfc_init_ctx(struct st21nfc_ctx *ctx)
{
	uint8_t *p = (uint8_t *)ctx;
	for (size_t i = 0; i < sizeof(*ctx); i++) {
		p[i] = 0u;
	}
	ctx->state = ST21NFC_STATE_OFF;
}

static inline int
st21nfc_build_core_reset(struct st21nfc_ctx *ctx, bool reset_cfg,
    uint8_t *out, size_t cap, size_t *out_len)
{
	if (ctx == NULL || out == NULL || out_len == NULL) {
		return NCI_ERR_NULL;
	}
	uint8_t p[1] = { reset_cfg ? 0x01u : 0x00u };
	int rc = nci_encode_pkt(NCI_MT_CMD, NCI_PBF_LAST, NCI_GID_CORE, NCI_OID_CORE_RESET,
	    p, sizeof(p), out, cap, out_len);
	if (rc == NCI_OK) {
		ctx->reset_gpio_high = true;
		ctx->state = ST21NFC_STATE_RESET_WAIT_RSP;
		ctx->tx_cmds++;
	}
	return rc;
}

static inline int
st21nfc_build_core_init_v2(struct st21nfc_ctx *ctx,
    uint8_t *out, size_t cap, size_t *out_len)
{
	if (ctx == NULL || out == NULL || out_len == NULL) {
		return NCI_ERR_NULL;
	}
	/* NCI 2.0 CORE_INIT_CMD: 2 feature-enable bytes (0x00, 0x00) */
	uint8_t p[2] = { 0x00u, 0x00u };
	int rc = nci_encode_pkt(NCI_MT_CMD, NCI_PBF_LAST, NCI_GID_CORE, NCI_OID_CORE_INIT,
	    p, sizeof(p), out, cap, out_len);
	if (rc == NCI_OK) {
		ctx->state = ST21NFC_STATE_INIT_WAIT_RSP;
		ctx->tx_cmds++;
	}
	return rc;
}

static inline int
st21nfc_build_discover_map(struct st21nfc_ctx *ctx,
    uint8_t *out, size_t cap, size_t *out_len)
{
	if (ctx == NULL || out == NULL || out_len == NULL) {
		return NCI_ERR_NULL;
	}
	/* Map T1T/T2T/T3T -> FRAME poll, ISO-DEP (T4T) -> ISO-DEP poll */
	uint8_t p[13] = {
		0x04u, /* 4 mapping entries */
		NCI_RF_PROTO_T1T,    0x01u, NCI_RF_INTF_FRAME,
		NCI_RF_PROTO_T2T,    0x01u, NCI_RF_INTF_FRAME,
		NCI_RF_PROTO_T3T,    0x01u, NCI_RF_INTF_FRAME,
		NCI_RF_PROTO_ISODEP, 0x01u, NCI_RF_INTF_ISODEP,
	};
	int rc = nci_encode_pkt(NCI_MT_CMD, NCI_PBF_LAST, NCI_GID_RF, NCI_OID_RF_DISCOVER_MAP,
	    p, sizeof(p), out, cap, out_len);
	if (rc == NCI_OK) {
		ctx->state = ST21NFC_STATE_DISCOVER_MAP_WAIT_RSP;
		ctx->tx_cmds++;
	}
	return rc;
}

static inline int
st21nfc_build_discover(struct st21nfc_ctx *ctx,
    uint8_t *out, size_t cap, size_t *out_len)
{
	if (ctx == NULL || out == NULL || out_len == NULL) {
		return NCI_ERR_NULL;
	}
	uint8_t p[9] = {
		0x04u, /* 4 tech/mode configs */
		NCI_RF_MODE_POLL_A, 0x01u,
		NCI_RF_MODE_POLL_B, 0x01u,
		NCI_RF_MODE_POLL_F, 0x01u,
		NCI_RF_MODE_POLL_V, 0x01u,
	};
	int rc = nci_encode_pkt(NCI_MT_CMD, NCI_PBF_LAST, NCI_GID_RF, NCI_OID_RF_DISCOVER,
	    p, sizeof(p), out, cap, out_len);
	if (rc == NCI_OK) {
		ctx->state = ST21NFC_STATE_DISCOVER_WAIT_RSP;
		ctx->tx_cmds++;
	}
	return rc;
}

static inline int
st21nfc_build_deactivate(struct st21nfc_ctx *ctx, uint8_t type,
    uint8_t *out, size_t cap, size_t *out_len)
{
	if (ctx == NULL || out == NULL || out_len == NULL) {
		return NCI_ERR_NULL;
	}
	uint8_t p[1] = { type };
	int rc = nci_encode_pkt(NCI_MT_CMD, NCI_PBF_LAST, NCI_GID_RF, NCI_OID_RF_DEACTIVATE,
	    p, sizeof(p), out, cap, out_len);
	if (rc == NCI_OK) {
		ctx->state = ST21NFC_STATE_QUIESCING;
		ctx->tx_cmds++;
	}
	return rc;
}

/* Type 2 Tag READ command (reads 16 bytes = 4 blocks starting at block_no) */
static inline int
st21nfc_build_t2t_read(uint8_t block_no, uint8_t *out, size_t cap, size_t *out_len)
{
	uint8_t p[2] = { 0x30u, block_no };
	return nci_encode_pkt(NCI_MT_DATA, NCI_PBF_LAST, 0x00u, 0x00u, p, sizeof(p), out, cap, out_len);
}

/* Type 4 Tag ISO 7816-4 SELECT NDEF Application AID (D2760000850101) */
static inline int
st21nfc_build_t4t_select_ndef_app(uint8_t *out, size_t cap, size_t *out_len)
{
	static const uint8_t apdu[] = {
		0x00u, 0xa4u, 0x04u, 0x00u, 0x07u,
		0xd2u, 0x76u, 0x00u, 0x00u, 0x85u, 0x01u, 0x01u, 0x00u
	};
	return nci_encode_pkt(NCI_MT_DATA, NCI_PBF_LAST, 0x00u, 0x00u, apdu, sizeof(apdu), out, cap, out_len);
}

/* Process an incoming NCI 2.0 packet and advance ST21NFC state machine */
static inline int
st21nfc_handle_rx(struct st21nfc_ctx *ctx, const uint8_t *raw, size_t raw_len)
{
	if (ctx == NULL || raw == NULL) {
		return NCI_ERR_NULL;
	}
	struct nci_packet pkt;
	int rc = nci_decode_pkt(raw, raw_len, &pkt);
	if (rc != NCI_OK) {
		ctx->errors++;
		return rc;
	}

	const uint8_t *pl = NULL;
	size_t plen = 0u;
	rc = nci_reasm_feed(&ctx->reasm, &pkt, &pl, &plen);
	if (rc == NCI_MORE_FRAGMENTS) {
		return NCI_MORE_FRAGMENTS;
	}
	if (rc != NCI_OK) {
		ctx->errors++;
		return rc;
	}

	if (pkt.mt == NCI_MT_RSP) {
		ctx->rx_rsps++;
		if (pkt.gid == NCI_GID_CORE && pkt.oid == NCI_OID_CORE_RESET) {
			if (plen < 1u) {
				ctx->errors++;
				return NCI_ERR_LEN;
			}
			ctx->last_status = pl[0];
			if (pl[0] != NCI_STATUS_OK) {
				ctx->state = ST21NFC_STATE_ERROR;
				ctx->errors++;
				return NCI_ERR_STATUS;
			}
			/* NCI 2.0 CORE_RESET_RSP has only 1 byte (status); wait for CORE_RESET_NTF. */
			ctx->state = ST21NFC_STATE_RESET_WAIT_NTF;
			return NCI_OK;
		}
		if (pkt.gid == NCI_GID_CORE && pkt.oid == NCI_OID_CORE_INIT) {
			/* NCI 2.0 Table 9 CORE_INIT_RSP:
			 *   [0]      status
			 *   [1..4]   nfcc_features
			 *   [5]      max_logical_connections
			 *   [6..7]   max_routing_table_size
			 *   [8]      max_ctrl_pkt_payload_len
			 *   [9]      max_data_pkt_payload_static_hci
			 *   [10]     credits_static_hci
			 *   [11..12] max_nfcv_rf_frame_size
			 *   [13]     num_supported_rf_interfaces (N)
			 *   followed by N variable-length records { rf_intf(1), num_ext(1), ext[num_ext] }. */
			if (plen < 14u) {
				ctx->errors++;
				return NCI_ERR_LEN;
			}
			ctx->last_status = pl[0];
			if (pl[0] != NCI_STATUS_OK) {
				ctx->state = ST21NFC_STATE_ERROR;
				ctx->errors++;
				return NCI_ERR_STATUS;
			}
			uint8_t n_rf = pl[13];
			size_t pos = 14u;
			for (uint8_t i = 0u; i < n_rf; i++) {
				if (plen - pos < 2u) {
					ctx->errors++;
					return NCI_ERR_LEN;
				}
				uint8_t ext_cnt = pl[pos + 1u];
				pos += 2u;
				if (plen - pos < (size_t)ext_cnt) {
					ctx->errors++;
					return NCI_ERR_LEN;
				}
				pos += (size_t)ext_cnt;
			}
			if (pos != plen) {
				ctx->errors++;
				return NCI_ERR_LEN;
			}
			ctx->num_rf_interfaces = n_rf;
			ctx->max_ctrl_pkt_len = pl[8];
			ctx->state = ST21NFC_STATE_DISCOVER_MAP_READY;
			return NCI_OK;
		}
		if (pkt.gid == NCI_GID_RF && pkt.oid == NCI_OID_RF_DISCOVER_MAP) {
			if (plen < 1u) {
				ctx->errors++;
				return NCI_ERR_LEN;
			}
			ctx->last_status = pl[0];
			if (pl[0] != NCI_STATUS_OK) {
				ctx->state = ST21NFC_STATE_ERROR;
				ctx->errors++;
				return NCI_ERR_STATUS;
			}
			ctx->state = ST21NFC_STATE_DISCOVER_READY;
			return NCI_OK;
		}
		if (pkt.gid == NCI_GID_RF && pkt.oid == NCI_OID_RF_DISCOVER) {
			if (plen < 1u) {
				ctx->errors++;
				return NCI_ERR_LEN;
			}
			ctx->last_status = pl[0];
			if (pl[0] != NCI_STATUS_OK) {
				ctx->state = ST21NFC_STATE_ERROR;
				ctx->errors++;
				return NCI_ERR_STATUS;
			}
			ctx->state = ST21NFC_STATE_DISCOVERING;
			return NCI_OK;
		}
		if (pkt.gid == NCI_GID_RF && pkt.oid == NCI_OID_RF_DEACTIVATE) {
			if (plen < 1u) {
				ctx->errors++;
				return NCI_ERR_LEN;
			}
			ctx->last_status = pl[0];
			ctx->tag.present = false;
			if (ctx->state == ST21NFC_STATE_QUIESCING) {
				ctx->state = ST21NFC_STATE_STANDBY;
			}
			return pl[0] == NCI_STATUS_OK ? NCI_OK : NCI_ERR_STATUS;
		}
		return NCI_OK;
	}

	if (pkt.mt == NCI_MT_NTF) {
		ctx->rx_ntfs++;
		if (pkt.gid == NCI_GID_CORE && pkt.oid == NCI_OID_CORE_RESET) {
			/* NCI 2.0 Table 6 CORE_RESET_NTF:
			 *   reason(1) + cfg_status(1) + nci_ver(1) + mfg_id(1) + mfg_len(1) + mfg_info[mfg_len] */
			if (plen < 5u || plen != 5u + (size_t)pl[4]) {
				ctx->errors++;
				return NCI_ERR_LEN;
			}
			if (pl[2] < 0x20u) {
				ctx->errors++;
				return NCI_ERR_FORMAT;
			}
			ctx->nci_version = pl[2];
			if (ctx->state == ST21NFC_STATE_RESET_WAIT_NTF ||
			    ctx->state == ST21NFC_STATE_RESET_WAIT_RSP) {
				ctx->state = ST21NFC_STATE_INIT_READY;
			}
			return NCI_OK;
		}
		if (pkt.gid == NCI_GID_RF && pkt.oid == NCI_OID_RF_INTF_ACTIVATED_NTF) {
			/* Minimum: disc_id(1)+intf(1)+proto(1)+mode(1)+max_data(1)+credits(1)+spec_len(1) */
			if (plen < 7u) {
				ctx->errors++;
				return NCI_ERR_LEN;
			}
			uint8_t spec_len = pl[6];
			if (7u + (size_t)spec_len > plen) {
				ctx->errors++;
				return NCI_ERR_LEN;
			}
			ctx->tag.present = true;
			ctx->tag.rf_disc_id = pl[0];
			ctx->tag.rf_interface = pl[1];
			ctx->tag.rf_protocol = pl[2];
			ctx->tag.rf_mode = pl[3];
			ctx->tag.uid_len = 0u;
			/* For NFC-A Poll (0x00): sens_res(2) + nfcid1_len(1) + nfcid1[n] */
			if (pl[3] == NCI_RF_MODE_POLL_A && spec_len >= 3u) {
				uint8_t ulen = pl[7u + 2u];
				if (ulen <= 10u && 3u + (size_t)ulen <= (size_t)spec_len) {
					ctx->tag.uid_len = ulen;
					for (uint8_t i = 0; i < ulen; i++) {
						ctx->tag.uid[i] = pl[7u + 3u + i];
					}
				}
			}
			ctx->state = ST21NFC_STATE_TAG_ACTIVE;
			return NCI_OK;
		}
		if (pkt.gid == NCI_GID_RF && pkt.oid == NCI_OID_RF_DEACTIVATE) {
			ctx->tag.present = false;
			ctx->state = ST21NFC_STATE_DISCOVERING;
			return NCI_OK;
		}
		return NCI_OK;
	}

	return NCI_OK;
}

static inline void
st21nfc_quiesce(struct st21nfc_ctx *ctx)
{
	if (ctx == NULL) {
		return;
	}
	nci_reasm_reset(&ctx->reasm);
	ctx->tag.present = false;
	ctx->reset_gpio_high = false;
	ctx->clkreq_enabled = false;
	ctx->state = ST21NFC_STATE_STANDBY;
}

/* ---- Type 2 Tag TLV extractor (finds 0x03 NDEF Message TLV) ---- */
static inline int
ndef_extract_t2t_tlv(const uint8_t *area, size_t area_len,
    const uint8_t **ndef_ptr, size_t *ndef_len)
{
	if (area == NULL || ndef_ptr == NULL || ndef_len == NULL) {
		return NCI_ERR_NULL;
	}
	/* Validate CC header (bytes 0..3): magic 0xE1 */
	if (area_len < 4u || area[0] != 0xe1u) {
		return NCI_ERR_FORMAT;
	}
	size_t off = 4u;
	while (off < area_len) {
		uint8_t tag = area[off++];
		if (tag == 0x00u) {
			continue; /* NULL TLV */
		}
		if (tag == 0xfeu) {
			break; /* Terminator TLV */
		}
		if (off >= area_len) {
			return NCI_ERR_LEN;
		}
		size_t tlen = area[off++];
		if (tlen == 0xffu) {
			if (off + 2u > area_len) {
				return NCI_ERR_LEN;
			}
			tlen = ((size_t)area[off] << 8) | (size_t)area[off + 1u];
			off += 2u;
		}
		if (tlen > area_len - off) {
			return NCI_ERR_LEN;
		}
		if (tag == 0x03u) {
			*ndef_ptr = area + off;
			*ndef_len = tlen;
			return NCI_OK;
		}
		off += tlen;
	}
	return NCI_ERR_FORMAT;
}

/* ---- Standard NFC Forum NDEF Message Parser ---- */
static inline int
ndef_parse_message(const uint8_t *msg, size_t msg_len,
    struct ndef_record *recs, size_t max_recs, size_t *out_count)
{
	if (msg == NULL || recs == NULL || out_count == NULL) {
		return NCI_ERR_NULL;
	}
	if (msg_len == 0u || max_recs == 0u) {
		return NCI_ERR_LEN;
	}

	size_t off = 0u;
	size_t count = 0u;
	bool saw_me = false;

	while (off < msg_len) {
		if (count >= max_recs) {
			return NCI_ERR_OVERFLOW;
		}
		uint8_t hdr = msg[off++];
		struct ndef_record *r = &recs[count];
		uint8_t *rp = (uint8_t *)r;
		for (size_t i = 0; i < sizeof(*r); i++) {
			rp[i] = 0u;
		}

		r->mb = (hdr & 0x80u) != 0u;
		r->me = (hdr & 0x40u) != 0u;
		r->cf = (hdr & 0x20u) != 0u;
		r->sr = (hdr & 0x10u) != 0u;
		r->il = (hdr & 0x08u) != 0u;
		r->tnf = (uint8_t)(hdr & 0x07u);

		if (count == 0u && !r->mb) {
			return NCI_ERR_FORMAT;
		}
		if (count > 0u && r->mb) {
			return NCI_ERR_FORMAT;
		}
		if (r->tnf == 0x07u) {
			return NCI_ERR_FORMAT; /* Reserved TNF */
		}

		if (off >= msg_len) {
			return NCI_ERR_LEN;
		}
		uint8_t tlen = msg[off++];
		uint32_t plen = 0u;
		if (r->sr) {
			if (off >= msg_len) {
				return NCI_ERR_LEN;
			}
			plen = msg[off++];
		} else {
			if (msg_len - off < 4u) {
				return NCI_ERR_LEN;
			}
			plen = ((uint32_t)msg[off] << 24) |
			       ((uint32_t)msg[off + 1u] << 16) |
			       ((uint32_t)msg[off + 2u] << 8) |
			       (uint32_t)msg[off + 3u];
			off += 4u;
		}

		uint8_t ilen = 0u;
		if (r->il) {
			if (off >= msg_len) {
				return NCI_ERR_LEN;
			}
			ilen = msg[off++];
		}

		if (tlen > NDEF_MAX_TYPE_LEN || ilen > NDEF_MAX_ID_LEN || plen > NDEF_MAX_PAYLOAD_LEN) {
			return NCI_ERR_OVERFLOW;
		}
		if ((size_t)tlen > msg_len - off) {
			return NCI_ERR_LEN;
		}
		r->type_len = tlen;
		for (size_t i = 0; i < (size_t)tlen; i++) {
			r->type[i] = msg[off + i];
		}
		off += (size_t)tlen;

		if ((size_t)ilen > msg_len - off) {
			return NCI_ERR_LEN;
		}
		r->id_len = ilen;
		for (size_t i = 0; i < (size_t)ilen; i++) {
			r->id[i] = msg[off + i];
		}
		off += (size_t)ilen;

		if ((size_t)plen > msg_len - off) {
			return NCI_ERR_LEN;
		}
		r->payload_len = plen;
		for (size_t i = 0; i < (size_t)plen; i++) {
			r->payload[i] = msg[off + i];
		}
		off += (size_t)plen;

		count++;
		if (r->me) {
			saw_me = true;
			break;
		}
	}

	if (!saw_me || off != msg_len) {
		return NCI_ERR_FORMAT;
	}
	*out_count = count;
	return NCI_OK;
}

/* ---- Type 4 Tag Capability Container (CC, ISO/IEC 7816-4 E103) parser ---- */
struct ndef_t4t_cc {
	uint16_t cc_len;
	uint8_t  mapping_ver;
	uint16_t mle;
	uint16_t mlc;
	uint16_t ndef_file_id;
	uint16_t max_ndef_size;
	uint8_t  read_access;
	uint8_t  write_access;
};

static inline int
ndef_parse_t4t_cc(const uint8_t *cc, size_t len, struct ndef_t4t_cc *out)
{
	if (cc == NULL || out == NULL) {
		return NCI_ERR_NULL;
	}
	if (len < 15u) {
		return NCI_ERR_LEN;
	}
	uint16_t cc_len = (uint16_t)(((uint16_t)cc[0] << 8) | cc[1]);
	if (cc_len < 15u || cc_len > len) {
		return NCI_ERR_FORMAT;
	}
	/* NDEF File Control TLV (tag 0x04, len 0x06) */
	if (cc[7] != 0x04u || cc[8] != 0x06u) {
		return NCI_ERR_FORMAT;
	}
	out->cc_len = cc_len;
	out->mapping_ver = cc[2];
	out->mle = (uint16_t)(((uint16_t)cc[3] << 8) | cc[4]);
	out->mlc = (uint16_t)(((uint16_t)cc[5] << 8) | cc[6]);
	out->ndef_file_id = (uint16_t)(((uint16_t)cc[9] << 8) | cc[10]);
	out->max_ndef_size = (uint16_t)(((uint16_t)cc[11] << 8) | cc[12]);
	out->read_access = cc[13];
	out->write_access = cc[14];
	return NCI_OK;
}

/* ---- NFC Forum URI prefix expansion helper (codes 0x00..0x06 common subset + bounds-safe) ---- */
static inline int
ndef_decode_uri_prefix(uint8_t code, const char **prefix)
{
	if (prefix == NULL) {
		return NCI_ERR_NULL;
	}
	static const char *const tbl[] = {
		"",
		"http://www.",
		"https://www.",
		"http://",
		"https://",
		"tel:",
		"mailto:",
	};
	if (code >= (uint8_t)(sizeof(tbl) / sizeof(tbl[0]))) {
		return NCI_ERR_FORMAT;
	}
	*prefix = tbl[code];
	return NCI_OK;
}

#endif /* HAKIOS_ST21NFC_NCI_CORE_H */
