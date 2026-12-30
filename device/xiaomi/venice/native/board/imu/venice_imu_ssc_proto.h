/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Pure integer Qualcomm SSC QMI (service 400) + proto2 encoder/decoder for
 * SM8950 (Xiaomi 18 "venice") LSM6DSV accel/gyro telemetry.
 * Zero floating-point / SIMD instructions; safe for arm64e kernel (-mgeneral-regs-only)
 * and host unit tests (-O2, ASan+UBSan).
 */
#ifndef VENICE_IMU_SSC_PROTO_H
#define VENICE_IMU_SSC_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define VISSC_QMI_SERVICE       400u
#define VISSC_QMI_CONTROL       0x0020u
#define VISSC_QMI_REPORT_SMALL  0x0021u
#define VISSC_QMI_REPORT_LARGE  0x0022u

#define VISSC_LOOKUP_SUID       0xababababababababull
#define VISSC_MSG_DISABLE       10u
#define VISSC_MSG_LOOKUP        512u
#define VISSC_MSG_STREAM        513u
#define VISSC_MSG_ON_CHANGE     514u
#define VISSC_EVT_LOOKUP        768u
#define VISSC_EVT_PROX          769u
#define VISSC_EVT_PICKUP        769u
#define VISSC_EVT_STEP          1025u
#define VISSC_EVT_SAMPLE        1025u

#define VISSC_RATE_1_HZ_BITS    0x3f800000u /* 1.0f IEEE-754 (barometer BMP5) */
#define VISSC_RATE_2_HZ_BITS    0x40000000u /* 2.0f IEEE-754 (ALS fallback) */
#define VISSC_RATE_5_HZ_BITS    0x40a00000u /* 5.0f IEEE-754 */
#define VISSC_RATE_10_HZ_BITS   0x41200000u /* 10.0f IEEE-754 (default accel/gyro/mag) */
#define VISSC_RATE_50_HZ_BITS   0x42480000u /* 50.0f IEEE-754 (opt-in imu_hz=50) */
#define VISSC_RATE_60_HZ_BITS   0x42700000u /* 60.0f IEEE-754 (opt-in imu_hz=60) */

static inline uint32_t
vissc_als_rate_bits(uint32_t hz)
{
	static const uint32_t tbl[10] = {
		0x3f800000u, 0x40000000u, 0x40400000u, 0x40800000u, 0x40a00000u,
		0x40c00000u, 0x40e00000u, 0x41000000u, 0x41100000u, 0x41200000u,
	};
	if (hz < 1u) {
		hz = 1u;
	} else if (hz > 10u) {
		hz = 10u;
	}
	return tbl[hz - 1u];
}

struct vissc_pb {
	uint8_t *at;
	size_t room;
	size_t len;
	bool overflow;
};

static inline void
vissc_pb_byte(struct vissc_pb *p, uint8_t b)
{
	if (p->len < p->room) {
		p->at[p->len++] = b;
	} else {
		p->overflow = true;
	}
}

static inline void
vissc_pb_varint(struct vissc_pb *p, uint64_t v)
{
	do {
		vissc_pb_byte(p, (uint8_t)((v & 0x7fu) | (v > 0x7fu ? 0x80u : 0u)));
		v >>= 7;
	} while (v != 0u);
}

static inline void
vissc_pb_tag(struct vissc_pb *p, unsigned field, unsigned wire)
{
	vissc_pb_varint(p, ((uint64_t)field << 3) | (uint64_t)wire);
}

static inline void
vissc_pb_fixed(struct vissc_pb *p, unsigned field, uint64_t v, unsigned bytes)
{
	vissc_pb_tag(p, field, bytes == 8u ? 1u : 5u);
	for (unsigned i = 0u; i < bytes; i++) {
		vissc_pb_byte(p, (uint8_t)(v >> (8u * i)));
	}
}

static inline void
vissc_pb_bytes(struct vissc_pb *p, unsigned field, const void *data, size_t n)
{
	vissc_pb_tag(p, field, 2u);
	vissc_pb_varint(p, (uint64_t)n);
	for (size_t i = 0u; i < n; i++) {
		vissc_pb_byte(p, ((const uint8_t *)data)[i]);
	}
}

struct vissc_pr {
	const uint8_t *at;
	const uint8_t *end;
};

static inline bool
vissc_pr_varint(struct vissc_pr *r, uint64_t *v)
{
	*v = 0u;
	for (unsigned shift = 0u; shift < 64u && r->at < r->end; shift += 7u) {
		uint8_t b = *r->at++;
		*v |= (uint64_t)(b & 0x7fu) << shift;
		if ((b & 0x80u) == 0u) {
			return true;
		}
	}
	return false;
}

static inline bool
vissc_pr_field(struct vissc_pr *r, unsigned *field, unsigned *wire, uint64_t *value,
    const uint8_t **data, size_t *length)
{
	uint64_t key = 0u;

	if (r->at >= r->end || !vissc_pr_varint(r, &key)) {
		return false;
	}
	*field = (unsigned)(key >> 3);
	*wire = (unsigned)(key & 7u);
	*value = 0u;
	*data = NULL;
	*length = 0u;
	switch (*wire) {
	case 0u:
		return vissc_pr_varint(r, value);
	case 1u:
	case 5u: {
		unsigned bytes = (*wire == 1u) ? 8u : 4u;
		if ((size_t)(r->end - r->at) < bytes) {
			return false;
		}
		for (unsigned i = 0u; i < bytes; i++) {
			*value |= (uint64_t)r->at[i] << (8u * i);
		}
		r->at += bytes;
		return true;
	}
	case 2u:
		if (!vissc_pr_varint(r, value) || *value > (uint64_t)(r->end - r->at)) {
			return false;
		}
		*data = r->at;
		*length = (size_t)*value;
		r->at += *length;
		return true;
	default:
		return false;
	}
}

static inline bool
vissc_pr_suid(const uint8_t *data, size_t len, uint64_t *low, uint64_t *high)
{
	struct vissc_pr r = { data, data + len };
	unsigned field, wire, seen = 0u;
	uint64_t val;
	const uint8_t *bytes;
	size_t n;

	while (vissc_pr_field(&r, &field, &wire, &val, &bytes, &n)) {
		if (field == 1u && wire == 1u) {
			*low = val;
			seen |= 1u;
		} else if (field == 2u && wire == 1u) {
			*high = val;
			seen |= 2u;
		}
	}
	return seen == 3u;
}

/* Pure integer IEEE-754 single-precision float bits -> signed thousandths (milli-units). */
static inline int32_t
vissc_float_bits_to_milli(uint32_t bits)
{
	uint32_t exp_raw = (bits >> 23) & 0xffu;
	uint64_t mant = (uint64_t)(bits & 0x7fffffu) | 0x800000ull;
	int exp;
	int64_t val;

	if (exp_raw == 0u || exp_raw == 0xffu) {
		return 0;
	}
	exp = (int)exp_raw - 127;
	if (exp > 20) {
		val = 2000000000ll;
	} else if (exp < -30) {
		return 0;
	} else {
		int shift = exp - 23;
		if (shift >= 0) {
			val = (int64_t)((mant * 1000ull) << (unsigned)shift);
		} else {
			val = (int64_t)((mant * 1000ull) >> (unsigned)(-shift));
		}
	}
	if (val > 2000000000ll) {
		val = 2000000000ll;
	}
	return (bits & 0x80000000u) ? (int32_t)(-val) : (int32_t)val;
}

/* Convert accel milli-m/s^2 -> milli-g (1 g = 9.80665 m/s^2). */
static inline int32_t
vissc_mmps2_to_mg(int32_t mmps2)
{
	int64_t num = (int64_t)mmps2 * 1000ll;
	if (num >= 0) {
		return (int32_t)((num + 4903ll) / 9807ll);
	}
	return (int32_t)((num - 4903ll) / 9807ll);
}

static inline size_t
vissc_build_request(uint8_t *frame, size_t room, uint16_t txn,
    uint64_t low, uint64_t high, uint32_t msg_id, const uint8_t *body, size_t body_len)
{
	uint8_t id[24], who[8], wrapped[96], request[192];
	struct vissc_pb pid = { id, sizeof(id), 0u, false };
	struct vissc_pb pwho = { who, sizeof(who), 0u, false };
	struct vissc_pb pwrap = { wrapped, sizeof(wrapped), 0u, false };
	struct vissc_pb preq = { request, sizeof(request), 0u, false };
	size_t n;

	vissc_pb_fixed(&pid, 1u, low, 8u);
	vissc_pb_fixed(&pid, 2u, high, 8u);
	vissc_pb_tag(&pwho, 1u, 0u);
	vissc_pb_varint(&pwho, 1u); /* APSS */
	vissc_pb_tag(&pwho, 2u, 0u);
	vissc_pb_varint(&pwho, 0u); /* wakeup */
	if (body != NULL && body_len > 0u) {
		vissc_pb_bytes(&pwrap, 2u, body, body_len);
	}
	vissc_pb_bytes(&preq, 1u, id, pid.len);
	vissc_pb_fixed(&preq, 2u, msg_id, 4u);
	vissc_pb_bytes(&preq, 3u, who, pwho.len);
	vissc_pb_bytes(&preq, 4u, wrapped, pwrap.len);
	if (pid.overflow || pwho.overflow || pwrap.overflow || preq.overflow) {
		return 0u;
	}
	if (room < 7u + 5u + preq.len + 4u) {
		return 0u;
	}
	n = 7u;
	frame[n++] = 0x01u;
	frame[n++] = (uint8_t)((preq.len + 2u) & 0xffu);
	frame[n++] = (uint8_t)(((preq.len + 2u) >> 8) & 0xffu);
	frame[n++] = (uint8_t)(preq.len & 0xffu);
	frame[n++] = (uint8_t)((preq.len >> 8) & 0xffu);
	memcpy(frame + n, request, preq.len);
	n += preq.len;
	frame[n++] = 0x10u; /* report type TLV = 1 (large) */
	frame[n++] = 0x01u;
	frame[n++] = 0x00u;
	frame[n++] = 0x01u;

	frame[0] = 0x00u; /* QMI Request */
	frame[1] = (uint8_t)(txn & 0xffu);
	frame[2] = (uint8_t)((txn >> 8) & 0xffu);
	frame[3] = (uint8_t)(VISSC_QMI_CONTROL & 0xffu);
	frame[4] = (uint8_t)((VISSC_QMI_CONTROL >> 8) & 0xffu);
	frame[5] = (uint8_t)((n - 7u) & 0xffu);
	frame[6] = (uint8_t)(((n - 7u) >> 8) & 0xffu);
	return n;
}

static inline size_t
vissc_build_lookup(uint8_t *frame, size_t room, uint16_t txn, const char *data_type)
{
	uint8_t body[48];
	struct vissc_pb p = { body, sizeof(body), 0u, false };
	size_t tlen = strlen(data_type);

	vissc_pb_bytes(&p, 1u, data_type, tlen);
	vissc_pb_tag(&p, 2u, 0u);
	vissc_pb_varint(&p, 0u); /* register_updates = false */
	vissc_pb_tag(&p, 3u, 0u);
	vissc_pb_varint(&p, 0u); /* default_only = false (return all matching SUIDs) */
	if (p.overflow) {
		return 0u;
	}
	return vissc_build_request(frame, room, txn, VISSC_LOOKUP_SUID, VISSC_LOOKUP_SUID,
	    VISSC_MSG_LOOKUP, body, p.len);
}

static inline size_t
vissc_build_stream(uint8_t *frame, size_t room, uint16_t txn, uint64_t low, uint64_t high, uint32_t rate_bits)
{
	uint8_t body[8];
	struct vissc_pb p = { body, sizeof(body), 0u, false };

	vissc_pb_fixed(&p, 1u, rate_bits, 4u);
	if (p.overflow) {
		return 0u;
	}
	return vissc_build_request(frame, room, txn, low, high, VISSC_MSG_STREAM, body, p.len);
}

static inline size_t
vissc_build_on_change(uint8_t *frame, size_t room, uint16_t txn, uint64_t low, uint64_t high)
{
	return vissc_build_request(frame, room, txn, low, high, VISSC_MSG_ON_CHANGE, NULL, 0u);
}

static inline size_t
vissc_build_disable(uint8_t *frame, size_t room, uint16_t txn, uint64_t low, uint64_t high)
{
	return vissc_build_request(frame, room, txn, low, high, VISSC_MSG_DISABLE, NULL, 0u);
}

struct vissc_parsed_ind {
	bool is_indication;
	bool is_response;
	uint16_t qmi_msg_id;
	uint32_t evt_msg_id;
	uint64_t suid_low;
	uint64_t suid_high;
	bool got_accel_suid;
	uint64_t accel_low;
	uint64_t accel_high;
	bool got_gyro_suid;
	uint64_t gyro_low;
	uint64_t gyro_high;
	bool got_resamp_suid;
	uint64_t resamp_low;
	uint64_t resamp_high;
	bool got_als_suid;
	uint64_t als_low;
	uint64_t als_high;
	bool got_als_rear_suid;
	uint64_t als_rear_low;
	uint64_t als_rear_high;
	bool got_prox_suid;
	uint64_t prox_low;
	uint64_t prox_high;
	bool got_mag_suid;
	uint64_t mag_low;
	uint64_t mag_high;
	bool got_baro_suid;
	uint64_t baro_low;
	uint64_t baro_high;
	bool got_pickup_suid;
	uint64_t pickup_low;
	uint64_t pickup_high;
	bool got_step_suid;
	uint64_t step_low;
	uint64_t step_high;
	uint32_t lookup_suid_cnt;
	bool got_sample;
	uint32_t sample_bits[3];
	uint32_t sample_float_cnt;
	uint32_t sample_status;
	bool got_prox_event;
	bool prox_near;
	int32_t prox_raw_m;
	uint32_t prox_status;
	bool got_step_varint;
	uint64_t step_varint;
	bool got_phys_cfg;
	uint32_t phys_stream_type; /* 0=streaming, 1=on_change, 2=one_shot (ev=768 f8) */
	uint64_t sample_ts;
};

static inline void
vissc_parse_lookup_event(const uint8_t *data, size_t len, struct vissc_parsed_ind *out)
{
	struct vissc_pr r = { data, data + len };
	unsigned field, wire;
	uint64_t val, lo = 0u, hi = 0u, lo2 = 0u, hi2 = 0u;
	const uint8_t *bytes, *dtype = NULL;
	size_t n, dtype_len = 0u;
	bool have_id = false, have_id2 = false;

	while (vissc_pr_field(&r, &field, &wire, &val, &bytes, &n)) {
		if (field == 1u && wire == 2u) {
			dtype = bytes;
			dtype_len = n;
		} else if (field == 2u && wire == 2u) {
			uint64_t cand_lo = 0u, cand_hi = 0u;
			if (vissc_pr_suid(bytes, n, &cand_lo, &cand_hi)) {
				out->lookup_suid_cnt++;
				if (!have_id) {
					lo = cand_lo;
					hi = cand_hi;
					have_id = true;
				} else if (!have_id2 && (cand_lo != lo || cand_hi != hi)) {
					lo2 = cand_lo;
					hi2 = cand_hi;
					have_id2 = true;
				}
			}
		}
	}
	if (!have_id || dtype == NULL) {
		return;
	}
	if (dtype_len == 5u && memcmp(dtype, "accel", 5u) == 0) {
		out->got_accel_suid = true;
		out->accel_low = lo;
		out->accel_high = hi;
	} else if (dtype_len == 4u && memcmp(dtype, "gyro", 4u) == 0) {
		out->got_gyro_suid = true;
		out->gyro_low = lo;
		out->gyro_high = hi;
	} else if (dtype_len == 9u && memcmp(dtype, "resampler", 9u) == 0) {
		out->got_resamp_suid = true;
		out->resamp_low = lo;
		out->resamp_high = hi;
	} else if (dtype_len == 13u && memcmp(dtype, "ambient_light", 13u) == 0) {
		out->got_als_suid = true;
		out->als_low = lo;
		out->als_high = hi;
		if (have_id2) {
			out->got_als_rear_suid = true;
			out->als_rear_low = lo2;
			out->als_rear_high = hi2;
		}
	} else if (dtype_len == 9u && memcmp(dtype, "proximity", 9u) == 0) {
		out->got_prox_suid = true;
		out->prox_low = lo;
		out->prox_high = hi;
	} else if (dtype_len == 3u && memcmp(dtype, "mag", 3u) == 0) {
		out->got_mag_suid = true;
		out->mag_low = lo;
		out->mag_high = hi;
	} else if (dtype_len == 8u && memcmp(dtype, "pressure", 8u) == 0) {
		out->got_baro_suid = true;
		out->baro_low = lo;
		out->baro_high = hi;
	} else if (dtype_len == 6u && memcmp(dtype, "pickup", 6u) == 0) {
		out->got_pickup_suid = true;
		out->pickup_low = lo;
		out->pickup_high = hi;
	} else if (dtype_len == 12u && memcmp(dtype, "step_counter", 12u) == 0) {
		out->got_step_suid = true;
		out->step_low = lo;
		out->step_high = hi;
	}
}

static inline void
vissc_parse_phys_cfg_event(const uint8_t *data, size_t len, struct vissc_parsed_ind *out)
{
	struct vissc_pr r = { data, data + len };
	unsigned field, wire;
	uint64_t val;
	const uint8_t *bytes;
	size_t n;

	while (vissc_pr_field(&r, &field, &wire, &val, &bytes, &n)) {
		if (field == 8u && wire == 0u) {
			out->got_phys_cfg = true;
			out->phys_stream_type = (uint32_t)val;
		}
	}
}

static inline void
vissc_parse_sample_event(const uint8_t *data, size_t len, uint64_t ts, struct vissc_parsed_ind *out)
{
	struct vissc_pr r = { data, data + len };
	unsigned field, wire, count = 0u;
	uint64_t val;
	const uint8_t *bytes;
	size_t n;
	uint32_t vals[3] = { 0u, 0u, 0u };
	uint32_t status = 0u;

	while (vissc_pr_field(&r, &field, &wire, &val, &bytes, &n)) {
		if (field == 1u && wire == 5u && count < 3u) {
			vals[count++] = (uint32_t)val;
		} else if (field == 1u && wire == 0u) {
			/* sns_step_counter_event style: field 1 varint cumulative step count */
			out->got_step_varint = true;
			out->step_varint = val;
			out->sample_ts = ts;
		} else if (field == 1u && wire == 2u) {
			/* Packed repeated float (4 bytes each) */
			for (size_t off = 0u; off + 4u <= n && count < 3u; off += 4u) {
				vals[count++] = (uint32_t)bytes[off] |
				    ((uint32_t)bytes[off + 1u] << 8) |
				    ((uint32_t)bytes[off + 2u] << 16) |
				    ((uint32_t)bytes[off + 3u] << 24);
			}
		} else if (field == 2u && wire == 0u) {
			status = (uint32_t)val;
		}
	}
	if (count >= 1u) {
		out->sample_bits[0] = vals[0];
		out->sample_bits[1] = vals[1];
		out->sample_bits[2] = vals[2];
		out->sample_float_cnt = count;
		out->sample_status = status;
		out->sample_ts = ts;
		if (count == 3u) {
			out->got_sample = true;
		}
	}
}

static inline void
vissc_parse_prox_event(const uint8_t *data, size_t len, uint64_t ts, struct vissc_parsed_ind *out)
{
	struct vissc_pr r = { data, data + len };
	unsigned field, wire;
	uint64_t val;
	const uint8_t *bytes;
	size_t n;
	bool have_type = false;

	while (vissc_pr_field(&r, &field, &wire, &val, &bytes, &n)) {
		if (field == 1u && wire == 0u) {
			out->prox_near = (val != 0u);
			have_type = true;
		} else if (field == 2u && wire == 5u) {
			out->prox_raw_m = vissc_float_bits_to_milli((uint32_t)val);
		} else if (field == 3u && wire == 0u) {
			out->prox_status = (uint32_t)val;
		}
	}
	if (have_type) {
		out->got_prox_event = true;
		out->sample_ts = ts;
	}
}

static inline void
vissc_parse_qmi_packet(const uint8_t *pkt, size_t len, struct vissc_parsed_ind *out)
{
	memset(out, 0, sizeof(*out));
	if (pkt == NULL || len < 7u) {
		return;
	}
	uint8_t flags = pkt[0];
	uint16_t msg_id = (uint16_t)(pkt[3] | ((uint16_t)pkt[4] << 8));
	uint16_t body_len = (uint16_t)(pkt[5] | ((uint16_t)pkt[6] << 8));
	if ((size_t)7u + body_len > len) {
		return;
	}
	out->qmi_msg_id = msg_id;
	if (flags == 0x02u && msg_id == VISSC_QMI_CONTROL) {
		out->is_response = true;
		return;
	}
	if (flags != 0x04u || (msg_id != VISSC_QMI_REPORT_SMALL && msg_id != VISSC_QMI_REPORT_LARGE)) {
		return;
	}
	out->is_indication = true;

	/* Scan QMI TLVs for TLV 0x02 (protobuf sns_client_event_msg prefixed by 16-bit byte count) */
	size_t off = 7u, end = 7u + body_len;
	const uint8_t *pb = NULL;
	size_t pb_len = 0u;
	while (off + 3u <= end) {
		uint8_t tlv_type = pkt[off];
		uint16_t tlv_len = (uint16_t)(pkt[off + 1u] | ((uint16_t)pkt[off + 2u] << 8));
		off += 3u;
		if (off + tlv_len > end) {
			break;
		}
		if (tlv_type == 0x02u && tlv_len >= 2u) {
			uint16_t cnt = (uint16_t)(pkt[off] | ((uint16_t)pkt[off + 1u] << 8));
			if ((size_t)2u + cnt <= tlv_len) {
				pb = pkt + off + 2u;
				pb_len = cnt;
			}
			break;
		}
		off += tlv_len;
	}
	if (pb == NULL || pb_len == 0u) {
		return;
	}

	struct vissc_pr r = { pb, pb + pb_len };
	unsigned field, wire;
	uint64_t val;
	const uint8_t *bytes;
	size_t n;
	while (vissc_pr_field(&r, &field, &wire, &val, &bytes, &n)) {
		if (field == 1u && wire == 2u) {
			(void)vissc_pr_suid(bytes, n, &out->suid_low, &out->suid_high);
		} else if (field == 2u && wire == 2u) {
			struct vissc_pr er = { bytes, bytes + n };
			unsigned ef, ew;
			uint64_t ev, emsg = 0u, ets = 0u;
			const uint8_t *epay = NULL;
			size_t epay_len = 0u;
			while (vissc_pr_field(&er, &ef, &ew, &ev, &bytes, &n)) {
				if (ef == 1u && ew == 5u) {
					emsg = ev;
				} else if (ef == 2u && ew == 1u) {
					ets = ev;
				} else if (ef == 3u && ew == 2u) {
					epay = bytes;
					epay_len = n;
				}
			}
			if (emsg != 0u) {
				out->evt_msg_id = (uint32_t)emsg;
			}
			if (emsg == VISSC_EVT_LOOKUP && epay != NULL) {
				vissc_parse_lookup_event(epay, epay_len, out);
				vissc_parse_phys_cfg_event(epay, epay_len, out);
			} else if (emsg == VISSC_EVT_PROX && epay != NULL) {
				vissc_parse_prox_event(epay, epay_len, ets, out);
			} else if (emsg == VISSC_EVT_SAMPLE && epay != NULL) {
				vissc_parse_sample_event(epay, epay_len, ets, out);
			}
		}
	}
}

#endif /* VENICE_IMU_SSC_PROTO_H */
