/* SPDX-License-Identifier: APSL-2.0 */
#include "qrtr_qmi_loc_proto.h"

static void
wr16_le(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void
wr32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void
wr64_le(uint8_t *p, uint64_t v)
{
	wr32_le(p, (uint32_t)(v & 0xffffffffULL));
	wr32_le(p + 4u, (uint32_t)(v >> 32));
}

static uint16_t
rd16_le(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0]) | ((uint16_t)p[1] << 8));
}

static uint32_t
rd32_le(const uint8_t *p)
{
	return ((uint32_t)p[0]) |
	       ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static uint64_t
rd64_le(const uint8_t *p)
{
	return ((uint64_t)rd32_le(p)) | ((uint64_t)rd32_le(p + 4u) << 32);
}

int
qrtr_encode_hdr(const struct qrtr_hdr *h, uint8_t *out, uint32_t cap)
{
	if (h == (const struct qrtr_hdr *)0 || out == (uint8_t *)0 || cap < QRTR_HDR_V1_BYTES) {
		return LOC_ERR_NOSPC;
	}
	/* Linux QRTR v1 wire layout: 5x le32 */
	wr32_le(out + 0u, h->type);
	wr32_le(out + 4u, h->src_node);
	wr32_le(out + 8u, h->src_port);
	/* word 3: confirm_rx (bit 0) + size */
	wr32_le(out + 12u, (h->confirm_rx ? 1u : 0u));
	/* note: standard v1 packs [type, src_node, src_port, confirm_rx, size, dst_node, dst_port] (28 B)
	 * in kernel qrtr_hdr_v1, or 20 B legacy. We support full 28 B when cap >= 28. */
	wr32_le(out + 16u, h->size);
	if (cap >= 28u) {
		wr32_le(out + 20u, h->dst_node);
		wr32_le(out + 24u, h->dst_port);
		return 28;
	}
	return (int)QRTR_HDR_V1_BYTES;
}

int
qrtr_decode_hdr(const uint8_t *in, uint32_t len, struct qrtr_hdr *out)
{
	if (in == (const uint8_t *)0 || out == (struct qrtr_hdr *)0) {
		return LOC_ERR_EINVAL;
	}
	if (len < QRTR_HDR_V1_BYTES) {
		return LOC_ERR_TRUNC;
	}
	out->type       = rd32_le(in + 0u);
	out->src_node   = rd32_le(in + 4u);
	out->src_port   = rd32_le(in + 8u);
	out->confirm_rx = rd32_le(in + 12u);
	out->size       = rd32_le(in + 16u);
	if (len >= 28u) {
		out->dst_node = rd32_le(in + 20u);
		out->dst_port = rd32_le(in + 24u);
		return 28;
	}
	out->dst_node = 0u;
	out->dst_port = 0u;
	return (int)QRTR_HDR_V1_BYTES;
}

int
qrtr_parse_ctrl_pkt(const uint8_t *in, uint32_t len, struct qrtr_ctrl_event *out)
{
	/* Linux qrtr_ctrl_pkt: 5 x le32 = 20 bytes (cmd, service, instance, node, port) */
	if (in == (const uint8_t *)0 || out == (struct qrtr_ctrl_event *)0) {
		return LOC_ERR_EINVAL;
	}
	if (len < 20u) {
		return LOC_ERR_TRUNC;
	}
	out->cmd      = rd32_le(in + 0u);
	out->service  = rd32_le(in + 4u);
	out->instance = rd32_le(in + 8u);
	out->node     = rd32_le(in + 12u);
	out->port     = rd32_le(in + 16u);
	if (out->cmd != QRTR_TYPE_NEW_SERVER && out->cmd != QRTR_TYPE_DEL_SERVER &&
	    out->cmd != QRTR_TYPE_BYE && out->cmd != QRTR_TYPE_DEL_CLIENT) {
		return LOC_ERR_BAD_HDR;
	}
	return LOC_OK;
}

static int
tlv_append(uint8_t *buf, uint32_t cap, uint32_t *pos, uint8_t type,
           const uint8_t *val, uint16_t vlen)
{
	if (*pos > cap || (cap - *pos) < (uint32_t)(QMI_TLV_HDR_BYTES + vlen)) {
		return LOC_ERR_NOSPC;
	}
	buf[(*pos)++] = type;
	wr16_le(buf + *pos, vlen);
	*pos += 2u;
	for (uint16_t i = 0u; i < vlen; i++) {
		buf[(*pos)++] = val[i];
	}
	return LOC_OK;
}

static int
qmi_finalize(uint8_t *out, uint32_t cap, uint8_t ctl_flag, uint16_t txn_id,
             uint16_t msg_id, uint32_t total_len)
{
	if (total_len < QMI_HDR_BYTES || total_len > cap ||
	    (total_len - QMI_HDR_BYTES) > 0xffffu) {
		return LOC_ERR_NOSPC;
	}
	out[0] = ctl_flag;
	wr16_le(out + 1u, txn_id);
	wr16_le(out + 3u, msg_id);
	wr16_le(out + 5u, (uint16_t)(total_len - QMI_HDR_BYTES));
	return (int)total_len;
}

int
qmi_loc_build_reg_events(uint16_t txn_id, uint64_t evt_mask, uint8_t *out, uint32_t cap)
{
	if (out == (uint8_t *)0 || cap < QMI_HDR_BYTES) {
		return LOC_ERR_NOSPC;
	}
	uint32_t pos = QMI_HDR_BYTES;
	uint8_t v[8];
	wr64_le(v, evt_mask);
	int rc = tlv_append(out, cap, &pos, 0x01u, v, 8u);
	if (rc != LOC_OK) {
		return rc;
	}
	return qmi_finalize(out, cap, QMI_CTL_FLAG_REQ, txn_id, QMI_LOC_REG_EVENTS_REQ, pos);
}

int
qmi_loc_build_start(uint16_t txn_id, uint8_t session_id, uint32_t min_interval_ms,
                    uint8_t *out, uint32_t cap)
{
	if (out == (uint8_t *)0 || cap < QMI_HDR_BYTES) {
		return LOC_ERR_NOSPC;
	}
	uint32_t pos = QMI_HDR_BYTES;
	int rc = tlv_append(out, cap, &pos, QMI_LOC_TLV_SESSION_ID, &session_id, 1u);
	if (rc != LOC_OK) {
		return rc;
	}
	uint8_t iv[4];
	wr32_le(iv, min_interval_ms);
	rc = tlv_append(out, cap, &pos, 0x11u, iv, 4u);
	if (rc != LOC_OK) {
		return rc;
	}
	return qmi_finalize(out, cap, QMI_CTL_FLAG_REQ, txn_id, QMI_LOC_START_REQ, pos);
}

int
qmi_loc_build_stop(uint16_t txn_id, uint8_t session_id, uint8_t *out, uint32_t cap)
{
	if (out == (uint8_t *)0 || cap < QMI_HDR_BYTES) {
		return LOC_ERR_NOSPC;
	}
	uint32_t pos = QMI_HDR_BYTES;
	int rc = tlv_append(out, cap, &pos, QMI_LOC_TLV_SESSION_ID, &session_id, 1u);
	if (rc != LOC_OK) {
		return rc;
	}
	return qmi_finalize(out, cap, QMI_CTL_FLAG_REQ, txn_id, QMI_LOC_STOP_REQ, pos);
}

int
qmi_loc_build_pos_ind(uint16_t txn_id, const struct locationd_fix_record *rec,
                      uint8_t *out, uint32_t cap)
{
	if (rec == (const struct locationd_fix_record *)0 || out == (uint8_t *)0 || cap < QMI_HDR_BYTES) {
		return LOC_ERR_EINVAL;
	}
	uint32_t pos = QMI_HDR_BYTES;
	uint8_t b[8];
	int rc;

	rc = tlv_append(out, cap, &pos, QMI_LOC_TLV_SESSION_ID, &rec->session_id, 1u);
	if (rc != LOC_OK) return rc;
	rc = tlv_append(out, cap, &pos, QMI_LOC_TLV_SESSION_STATUS, &rec->session_status, 1u);
	if (rc != LOC_OK) return rc;
	if (rec->flags & LOC_FIX_FLAG_LL) {
		wr32_le(b, (uint32_t)rec->lat_e7);
		rc = tlv_append(out, cap, &pos, QMI_LOC_TLV_LAT_E7, b, 4u);
		if (rc != LOC_OK) return rc;
		wr32_le(b, (uint32_t)rec->lon_e7);
		rc = tlv_append(out, cap, &pos, QMI_LOC_TLV_LON_E7, b, 4u);
		if (rc != LOC_OK) return rc;
		wr32_le(b, rec->hor_unc_mm);
		rc = tlv_append(out, cap, &pos, QMI_LOC_TLV_HOR_UNC_MM, b, 4u);
		if (rc != LOC_OK) return rc;
	}
	if (rec->flags & LOC_FIX_FLAG_ALT) {
		wr32_le(b, (uint32_t)rec->alt_mm);
		rc = tlv_append(out, cap, &pos, QMI_LOC_TLV_ALT_MM, b, 4u);
		if (rc != LOC_OK) return rc;
	}
	if (rec->flags & LOC_FIX_FLAG_SPEED) {
		wr32_le(b, rec->speed_cms);
		rc = tlv_append(out, cap, &pos, QMI_LOC_TLV_SPEED_CMS, b, 4u);
		if (rc != LOC_OK) return rc;
	}
	if (rec->flags & LOC_FIX_FLAG_UTC) {
		wr64_le(b, rec->utc_sec);
		rc = tlv_append(out, cap, &pos, QMI_LOC_TLV_UTC_SEC, b, 8u);
		if (rc != LOC_OK) return rc;
	}
	rc = tlv_append(out, cap, &pos, QMI_LOC_TLV_SV_USED, &rec->sv_used, 1u);
	if (rc != LOC_OK) return rc;

	return qmi_finalize(out, cap, QMI_CTL_FLAG_IND, txn_id, QMI_LOC_POS_REPORT_IND, pos);
}

int
qmi_loc_parse_pos_ind(const uint8_t *in, uint32_t len, struct locationd_fix_record *out)
{
	if (in == (const uint8_t *)0 || out == (struct locationd_fix_record *)0) {
		return LOC_ERR_EINVAL;
	}
	if (len < QMI_HDR_BYTES) {
		return LOC_ERR_TRUNC;
	}
	uint8_t ctl = in[0];
	uint16_t msg_id = rd16_le(in + 3u);
	uint16_t msg_len = rd16_le(in + 5u);
	if (ctl != QMI_CTL_FLAG_IND || msg_id != QMI_LOC_POS_REPORT_IND) {
		return LOC_ERR_BAD_HDR;
	}
	if ((uint32_t)QMI_HDR_BYTES + (uint32_t)msg_len > len) {
		return LOC_ERR_TRUNC;
	}

	uint8_t *z = (uint8_t *)out;
	for (uint32_t i = 0u; i < (uint32_t)sizeof(*out); i++) {
		z[i] = 0u;
	}
	out->magic = LOCATIOND_FIX_MAGIC;

	uint32_t pos = QMI_HDR_BYTES;
	uint32_t end = (uint32_t)QMI_HDR_BYTES + (uint32_t)msg_len;
	uint8_t got_lat = 0u, got_lon = 0u;
	while (pos < end) {
		if ((end - pos) < QMI_TLV_HDR_BYTES) {
			return LOC_ERR_TRUNC;
		}
		uint8_t t = in[pos];
		uint16_t l = rd16_le(in + pos + 1u);
		pos += QMI_TLV_HDR_BYTES;
		if ((end - pos) < l) {
			return LOC_ERR_TRUNC;
		}
		switch (t) {
		case QMI_LOC_TLV_SESSION_ID:
			if (l == 1u) out->session_id = in[pos];
			break;
		case QMI_LOC_TLV_SESSION_STATUS:
			if (l == 1u) out->session_status = in[pos];
			break;
		case QMI_LOC_TLV_LAT_E7:
			if (l == 4u) {
				out->lat_e7 = (int32_t)rd32_le(in + pos);
				got_lat = 1u;
			}
			break;
		case QMI_LOC_TLV_LON_E7:
			if (l == 4u) {
				out->lon_e7 = (int32_t)rd32_le(in + pos);
				got_lon = 1u;
			}
			break;
		case QMI_LOC_TLV_HOR_UNC_MM:
			if (l == 4u) out->hor_unc_mm = rd32_le(in + pos);
			break;
		case QMI_LOC_TLV_ALT_MM:
			if (l == 4u) {
				out->alt_mm = (int32_t)rd32_le(in + pos);
				out->flags |= LOC_FIX_FLAG_ALT;
			}
			break;
		case QMI_LOC_TLV_SPEED_CMS:
			if (l == 4u) {
				out->speed_cms = rd32_le(in + pos);
				out->flags |= LOC_FIX_FLAG_SPEED;
			}
			break;
		case QMI_LOC_TLV_UTC_SEC:
			if (l == 8u) {
				out->utc_sec = rd64_le(in + pos);
				out->flags |= LOC_FIX_FLAG_UTC;
			}
			break;
		case QMI_LOC_TLV_SV_USED:
			if (l == 1u) out->sv_used = in[pos];
			break;
		default:
			break;
		}
		pos += l;
	}
	if (got_lat != got_lon) {
		return LOC_ERR_BAD_HDR;
	}
	if (got_lat != 0u && got_lon != 0u) {
		out->flags |= LOC_FIX_FLAG_LL;
	}
	return LOC_OK;
}

int
qmi_loc_parse_sv_info_ind(const uint8_t *in, uint32_t len, struct loc_sv_summary *out)
{
	if (in == (const uint8_t *)0 || out == (struct loc_sv_summary *)0) {
		return LOC_ERR_EINVAL;
	}
	if (len < QMI_HDR_BYTES) {
		return LOC_ERR_TRUNC;
	}
	uint8_t ctl = in[0];
	uint16_t msg_id = rd16_le(in + 3u);
	uint16_t msg_len = rd16_le(in + 5u);
	if (ctl != QMI_CTL_FLAG_IND || msg_id != QMI_LOC_SV_INFO_IND) {
		return LOC_ERR_BAD_HDR;
	}
	if ((uint32_t)QMI_HDR_BYTES + (uint32_t)msg_len > len) {
		return LOC_ERR_TRUNC;
	}
	out->session_id = 0u;
	out->sv_total = 0u;
	out->sv_used = 0u;
	out->max_cn0_dbhz = 0u;

	uint32_t pos = QMI_HDR_BYTES;
	uint32_t end = (uint32_t)QMI_HDR_BYTES + (uint32_t)msg_len;
	while (pos < end) {
		if ((end - pos) < QMI_TLV_HDR_BYTES) {
			return LOC_ERR_TRUNC;
		}
		uint8_t t = in[pos];
		uint16_t l = rd16_le(in + pos + 1u);
		pos += QMI_TLV_HDR_BYTES;
		if ((end - pos) < l) {
			return LOC_ERR_TRUNC;
		}
		if (t == 0x01u && l == 1u) {
			out->session_id = in[pos];
		} else if (t == 0x10u && l >= 1u) {
			/* Compact SV list TLV: count(1) + count * {sv_used(1), cn0_dbhz(1)} */
			uint8_t cnt = in[pos];
			if ((uint32_t)(1u + (uint32_t)cnt * 2u) > (uint32_t)l) {
				return LOC_ERR_TRUNC;
			}
			out->sv_total = cnt;
			for (uint8_t i = 0u; i < cnt; i++) {
				if (in[pos + 1u + i * 2u] != 0u) {
					out->sv_used++;
				}
				if (in[pos + 2u + i * 2u] > out->max_cn0_dbhz) {
					out->max_cn0_dbhz = in[pos + 2u + i * 2u];
				}
			}
		}
		pos += l;
	}
	return LOC_OK;
}

int
loc_validate_fix_record(const struct locationd_fix_record *rec)
{
	if (rec == (const struct locationd_fix_record *)0) {
		return LOC_ERR_EINVAL;
	}
	if (rec->magic != LOCATIOND_FIX_MAGIC) {
		return LOC_ERR_BAD_HDR;
	}
	if ((rec->flags & LOC_FIX_FLAG_LL) != 0u) {
		if (rec->lat_e7 < -900000000 || rec->lat_e7 > 900000000 ||
		    rec->lon_e7 < -1800000000 || rec->lon_e7 > 1800000000) {
			return LOC_ERR_EINVAL;
		}
	}
	return LOC_OK;
}

void
loc_bridge_init(struct loc_bridge_session *bs, uint8_t session_id)
{
	if (bs == (struct loc_bridge_session *)0) {
		return;
	}
	uint8_t *z = (uint8_t *)bs;
	for (uint32_t i = 0u; i < (uint32_t)sizeof(*bs); i++) {
		z[i] = 0u;
	}
	bs->state = LOC_ST_IDLE;
	bs->session_id = session_id;
}

int
loc_bridge_on_ctrl_pkt(struct loc_bridge_session *bs, const uint8_t *pkt, uint32_t len)
{
	struct qrtr_ctrl_event ev;
	int rc;
	if (bs == (struct loc_bridge_session *)0) {
		return LOC_ERR_EINVAL;
	}
	rc = qrtr_parse_ctrl_pkt(pkt, len, &ev);
	if (rc != LOC_OK) {
		return rc;
	}
	if (ev.service == QMI_LOC_SERVICE_ID && ev.cmd == QRTR_TYPE_NEW_SERVER) {
		bs->modem_node = ev.node;
		bs->modem_port = ev.port;
		bs->state = LOC_ST_SERVER_FOUND;
	} else if (ev.cmd == QRTR_TYPE_DEL_SERVER &&
		   ev.service == QMI_LOC_SERVICE_ID &&
		   ev.node == bs->modem_node && ev.port == bs->modem_port) {
		bs->state = LOC_ST_IDLE;
	} else if (ev.cmd == QRTR_TYPE_BYE && ev.node == bs->modem_node) {
		bs->state = LOC_ST_IDLE;
	}
	return LOC_OK;
}

int
loc_bridge_on_pos_ind(struct loc_bridge_session *bs, const uint8_t *ind, uint32_t len)
{
	struct locationd_fix_record rec;
	int rc;
	if (bs == (struct loc_bridge_session *)0) {
		return LOC_ERR_EINVAL;
	}
	rc = qmi_loc_parse_pos_ind(ind, len, &rec);
	if (rc != LOC_OK) {
		bs->fixes_rejected++;
		return rc;
	}
	rc = loc_validate_fix_record(&rec);
	if (rc != LOC_OK) {
		bs->fixes_rejected++;
		return rc;
	}
	bs->last_fix = rec;
	bs->fixes_valid++;
	bs->state = LOC_ST_TRACKING;
	return LOC_OK;
}

static void
utc_days_to_ddmmyy(uint64_t utc_sec, uint32_t *dd, uint32_t *mm, uint32_t *yy)
{
	/* Howard Hinnant integer civil-from-days algorithm (zero FP). */
	int64_t z = (int64_t)(utc_sec / 86400ULL) + 719468;
	int64_t era = (z >= 0 ? z : z - 146096) / 146097;
	uint64_t doe = (uint64_t)(z - era * 146097);
	uint64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	int64_t y = (int64_t)yoe + era * 400;
	uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	uint64_t mp = (5 * doy + 2) / 153;
	uint32_t d = (uint32_t)(doy - (153 * mp + 2) / 5 + 1);
	uint32_t m = (uint32_t)(mp < 10 ? mp + 3 : mp - 9);
	y += (m <= 2 ? 1 : 0);
	*dd = d;
	*mm = m;
	*yy = (uint32_t)(y % 100);
}

static int
append_char(char *out, uint32_t cap, uint32_t *pos, char c)
{
	if (*pos + 1u >= cap) {
		return LOC_ERR_NOSPC;
	}
	out[(*pos)++] = c;
	out[*pos] = '\0';
	return LOC_OK;
}

static int
append_str(char *out, uint32_t cap, uint32_t *pos, const char *s)
{
	while (*s != '\0') {
		int rc = append_char(out, cap, pos, *s++);
		if (rc != LOC_OK) return rc;
	}
	return LOC_OK;
}

static int
append_u32_pad(char *out, uint32_t cap, uint32_t *pos, uint32_t v, uint32_t width)
{
	char tmp[12];
	uint32_t n = 0u;
	do {
		tmp[n++] = (char)('0' + (v % 10u));
		v /= 10u;
	} while (v != 0u && n < (uint32_t)sizeof(tmp));
	while (n < width && n < (uint32_t)sizeof(tmp)) {
		tmp[n++] = '0';
	}
	while (n > 0u) {
		int rc = append_char(out, cap, pos, tmp[--n]);
		if (rc != LOC_OK) return rc;
	}
	return LOC_OK;
}

static int
append_hex2(char *out, uint32_t cap, uint32_t *pos, uint8_t b)
{
	static const char hex[] = "0123456789ABCDEF";
	if (append_char(out, cap, pos, hex[(b >> 4) & 0xfu]) != LOC_OK) return LOC_ERR_NOSPC;
	return append_char(out, cap, pos, hex[b & 0xfu]);
}

static int
append_nmea_csum(char *out, uint32_t cap, uint32_t *pos)
{
	uint8_t x = 0u;
	for (uint32_t i = 1u; i < *pos; i++) {
		x ^= (uint8_t)out[i];
	}
	if (append_char(out, cap, pos, '*') != LOC_OK) return LOC_ERR_NOSPC;
	if (append_hex2(out, cap, pos, x) != LOC_OK) return LOC_ERR_NOSPC;
	if (append_str(out, cap, pos, "\r\n") != LOC_OK) return LOC_ERR_NOSPC;
	return (int)*pos;
}

static int
append_coord_dm(char *out, uint32_t cap, uint32_t *pos, int32_t e7, uint32_t deg_w)
{
	uint32_t abs_e7 = (e7 < 0) ? (uint32_t)(-(int64_t)e7) : (uint32_t)e7;
	uint32_t deg = abs_e7 / 10000000u;
	uint32_t frac = abs_e7 % 10000000u;
	uint64_t min_e4 = ((uint64_t)frac * 600000ULL) / 10000000ULL;
	uint32_t min_i = (uint32_t)(min_e4 / 10000ULL);
	uint32_t min_f = (uint32_t)(min_e4 % 10000ULL);
	if (append_u32_pad(out, cap, pos, deg, deg_w) != LOC_OK) return LOC_ERR_NOSPC;
	if (append_u32_pad(out, cap, pos, min_i, 2u) != LOC_OK) return LOC_ERR_NOSPC;
	if (append_char(out, cap, pos, '.') != LOC_OK) return LOC_ERR_NOSPC;
	return append_u32_pad(out, cap, pos, min_f, 4u);
}

int
loc_format_gpgga(const struct locationd_fix_record *rec, char *out, uint32_t cap)
{
	if (rec == (const struct locationd_fix_record *)0 || out == (char *)0 || cap < 16u) {
		return LOC_ERR_EINVAL;
	}
	if (loc_validate_fix_record(rec) != LOC_OK) {
		return LOC_ERR_EINVAL;
	}
	uint32_t pos = 0u;
	out[0] = '\0';
	uint32_t sod = (uint32_t)(rec->utc_sec % 86400ULL);
	uint32_t hh = sod / 3600u;
	uint32_t mm = (sod % 3600u) / 60u;
	uint32_t ss = sod % 60u;

	if (append_str(out, cap, &pos, "$GPGGA,") != LOC_OK) return LOC_ERR_NOSPC;
	if (append_u32_pad(out, cap, &pos, hh, 2u) != LOC_OK) return LOC_ERR_NOSPC;
	if (append_u32_pad(out, cap, &pos, mm, 2u) != LOC_OK) return LOC_ERR_NOSPC;
	if (append_u32_pad(out, cap, &pos, ss, 2u) != LOC_OK) return LOC_ERR_NOSPC;
	if (append_str(out, cap, &pos, ".00,") != LOC_OK) return LOC_ERR_NOSPC;
	if (append_coord_dm(out, cap, &pos, rec->lat_e7, 2u) != LOC_OK) return LOC_ERR_NOSPC;
	if (append_char(out, cap, &pos, ',') != LOC_OK) return LOC_ERR_NOSPC;
	if (append_char(out, cap, &pos, (rec->lat_e7 < 0) ? 'S' : 'N') != LOC_OK) return LOC_ERR_NOSPC;
	if (append_char(out, cap, &pos, ',') != LOC_OK) return LOC_ERR_NOSPC;
	if (append_coord_dm(out, cap, &pos, rec->lon_e7, 3u) != LOC_OK) return LOC_ERR_NOSPC;
	if (append_char(out, cap, &pos, ',') != LOC_OK) return LOC_ERR_NOSPC;
	if (append_char(out, cap, &pos, (rec->lon_e7 < 0) ? 'W' : 'E') != LOC_OK) return LOC_ERR_NOSPC;
	if (append_char(out, cap, &pos, ',') != LOC_OK) return LOC_ERR_NOSPC;
	if (append_u32_pad(out, cap, &pos, (rec->flags & LOC_FIX_FLAG_LL) ? 1u : 0u, 1u) != LOC_OK) return LOC_ERR_NOSPC;
	if (append_char(out, cap, &pos, ',') != LOC_OK) return LOC_ERR_NOSPC;
	if (append_u32_pad(out, cap, &pos, rec->sv_used, 2u) != LOC_OK) return LOC_ERR_NOSPC;
	if (append_str(out, cap, &pos, ",1.0,") != LOC_OK) return LOC_ERR_NOSPC;
	int32_t alt_m = rec->alt_mm / 1000;
	if (alt_m < 0) {
		if (append_char(out, cap, &pos, '-') != LOC_OK) return LOC_ERR_NOSPC;
		alt_m = -alt_m;
	}
	if (append_u32_pad(out, cap, &pos, (uint32_t)alt_m, 1u) != LOC_OK) return LOC_ERR_NOSPC;
	if (append_str(out, cap, &pos, ",M,0.0,M,,") != LOC_OK) return LOC_ERR_NOSPC;
	return append_nmea_csum(out, cap, &pos);
}

int
loc_format_gprmc(const struct locationd_fix_record *rec, char *out, uint32_t cap)
{
	if (rec == (const struct locationd_fix_record *)0 || out == (char *)0 || cap < 16u) {
		return LOC_ERR_EINVAL;
	}
	if (loc_validate_fix_record(rec) != LOC_OK) {
		return LOC_ERR_EINVAL;
	}
	uint32_t pos = 0u;
	out[0] = '\0';
	uint32_t sod = (uint32_t)(rec->utc_sec % 86400ULL);
	uint32_t hh = sod / 3600u;
	uint32_t mm = (sod % 3600u) / 60u;
	uint32_t ss = sod % 60u;
	/* knots = cm/s * 0.0194384 -> rounded integer tenth-knots */
	uint32_t kt10 = (uint32_t)((((uint64_t)rec->speed_cms * 194384ULL) + 500000ULL) / 1000000ULL);
	uint32_t dd = 1u, mon = 1u, yy = 26u;
	if ((rec->flags & LOC_FIX_FLAG_UTC) != 0u) {
		utc_days_to_ddmmyy(rec->utc_sec, &dd, &mon, &yy);
	}

	if (append_str(out, cap, &pos, "$GPRMC,") != LOC_OK) return LOC_ERR_NOSPC;
	if (append_u32_pad(out, cap, &pos, hh, 2u) != LOC_OK) return LOC_ERR_NOSPC;
	if (append_u32_pad(out, cap, &pos, mm, 2u) != LOC_OK) return LOC_ERR_NOSPC;
	if (append_u32_pad(out, cap, &pos, ss, 2u) != LOC_OK) return LOC_ERR_NOSPC;
	if (append_str(out, cap, &pos, ".00,") != LOC_OK) return LOC_ERR_NOSPC;
	if (append_char(out, cap, &pos, (rec->flags & LOC_FIX_FLAG_LL) ? 'A' : 'V') != LOC_OK) return LOC_ERR_NOSPC;
	if (append_char(out, cap, &pos, ',') != LOC_OK) return LOC_ERR_NOSPC;
	if (append_coord_dm(out, cap, &pos, rec->lat_e7, 2u) != LOC_OK) return LOC_ERR_NOSPC;
	if (append_char(out, cap, &pos, ',') != LOC_OK) return LOC_ERR_NOSPC;
	if (append_char(out, cap, &pos, (rec->lat_e7 < 0) ? 'S' : 'N') != LOC_OK) return LOC_ERR_NOSPC;
	if (append_char(out, cap, &pos, ',') != LOC_OK) return LOC_ERR_NOSPC;
	if (append_coord_dm(out, cap, &pos, rec->lon_e7, 3u) != LOC_OK) return LOC_ERR_NOSPC;
	if (append_char(out, cap, &pos, ',') != LOC_OK) return LOC_ERR_NOSPC;
	if (append_char(out, cap, &pos, (rec->lon_e7 < 0) ? 'W' : 'E') != LOC_OK) return LOC_ERR_NOSPC;
	if (append_char(out, cap, &pos, ',') != LOC_OK) return LOC_ERR_NOSPC;
	if (append_u32_pad(out, cap, &pos, kt10 / 10u, 1u) != LOC_OK) return LOC_ERR_NOSPC;
	if (append_char(out, cap, &pos, '.') != LOC_OK) return LOC_ERR_NOSPC;
	if (append_u32_pad(out, cap, &pos, kt10 % 10u, 1u) != LOC_OK) return LOC_ERR_NOSPC;
	if (append_str(out, cap, &pos, ",0.0,") != LOC_OK) return LOC_ERR_NOSPC;
	if (append_u32_pad(out, cap, &pos, dd, 2u) != LOC_OK) return LOC_ERR_NOSPC;
	if (append_u32_pad(out, cap, &pos, mon, 2u) != LOC_OK) return LOC_ERR_NOSPC;
	if (append_u32_pad(out, cap, &pos, yy, 2u) != LOC_OK) return LOC_ERR_NOSPC;
	if (append_str(out, cap, &pos, ",,,A") != LOC_OK) return LOC_ERR_NOSPC;
	return append_nmea_csum(out, cap, &pos);
}
