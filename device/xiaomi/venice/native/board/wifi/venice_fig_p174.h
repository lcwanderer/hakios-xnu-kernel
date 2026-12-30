/* SPDX-License-Identifier: APSL-2.0 */
/* Opt-in Fig v174 diagnostics and XO_TRIM_IND (TLV 0x27) gate helpers.
 * All runtime flags default to 0 so v173 behavior stays completely untouched
 * when wifi_p174 is omitted or 0.
 *
 * Bitmask (sanitized to 0x07):
 *   bit 0 (0x01) VENICE_P174_INITHEX_16_20: capture INITHEX frames f=16..20
 *                                           (dt=118..147 ms) without trimming
 *                                           existing Window A/E frames.
 *   bit 1 (0x02) VENICE_P174_RECFULL2_5FE:  capture 0b:5fe9 (<= 64 B, 2 samples)
 *                                           and lift RECFULL2 emit cap from
 *                                           30-31 B to <= 64 B for mod=0x0b
 *                                           msg={0x5fe1, 0x5fe2, 0x5fe9} only.
 *   bit 2 (0x04) VENICE_P174_NO_IND27:      force ind27_enable=0 (omit TLV 0x27
 *                                           XO_TRIM_IND in WLFW_IND_REGISTER),
 *                                           independent of fig_init_probe=3.
 *
 * Zero MMIO, zero sleep, zero side effects.
 */
#ifndef VENICE_FIG_P174_H
#define VENICE_FIG_P174_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P174_INITHEX_16_20        (1u << 0)
#define VENICE_P174_RECFULL2_5FE         (1u << 1)
#define VENICE_P174_NO_IND27             (1u << 2)
#define VENICE_P174_MASK                 0x07u

#define VENICE_P174_INITHEX_MIN_F        16u
#define VENICE_P174_INITHEX_MAX_F        20u
#define VENICE_P174_INITHEX_MIN_MS       118u
#define VENICE_P174_INITHEX_MAX_MS       147u
#define VENICE_P174_INITHEX_MAX_FRAMES   5u

#define VENICE_P174_RECFULL2_MAX_BYTES   64u
#define VENICE_P174_RECFULL2_5FE9_SAMPLES 2u

#define VENICE_P174_LOG_MAX_BYTES        148u
#define VENICE_P174_LOG_FMT \
	"VENICE-WIFI6-P174: flags=0x%x inithex16_20=%u rec5fe=%u no_ind27=%u\n"

struct venice_p174_recfull_5fe9_entry {
	bool     captured;
	uint8_t  mod_id;
	uint16_t msg_id;
	uint32_t ts_ticks;
	uint32_t base_ts;
	uint8_t  plen;
	uint8_t  copy_len;
	uint8_t  pad[2];
	uint8_t  body[VENICE_P174_RECFULL2_MAX_BYTES];
};

struct venice_p174_recfull_5fe9_cap {
	uint8_t count;
	struct venice_p174_recfull_5fe9_entry items[VENICE_P174_RECFULL2_5FE9_SAMPLES];
};

static inline uint32_t
venice_p174_sanitize(uint32_t raw)
{
	return raw & VENICE_P174_MASK;
}

static inline uint16_t
venice_p174_r16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
venice_p174_r32_le(const uint8_t *p)
{
	return (uint32_t)p[0] |
	       ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static inline bool
venice_p174_want_inithex_16_20(uint32_t raw_flags, bool dt_ok, uint32_t fidx,
    uint32_t dt_ms, uint32_t *gap_cnt, uint8_t *seen_mask)
{
	if ((venice_p174_sanitize(raw_flags) & VENICE_P174_INITHEX_16_20) == 0u) {
		return false;
	}
	if (!dt_ok || gap_cnt == 0 || *gap_cnt >= VENICE_P174_INITHEX_MAX_FRAMES) {
		return false;
	}
	if (fidx < VENICE_P174_INITHEX_MIN_F || fidx > VENICE_P174_INITHEX_MAX_F) {
		return false;
	}
	if (dt_ms < VENICE_P174_INITHEX_MIN_MS || dt_ms > VENICE_P174_INITHEX_MAX_MS) {
		return false;
	}
	uint8_t bit = (uint8_t)(1u << (fidx - VENICE_P174_INITHEX_MIN_F));
	if (seen_mask != 0) {
		if ((*seen_mask & bit) != 0u) {
			return false;
		}
		*seen_mask = (uint8_t)(*seen_mask | bit);
	}
	(*gap_cnt)++;
	return true;
}

static inline bool
venice_p174_is_5fe_target(uint8_t mod_id, uint16_t msg_id)
{
	return mod_id == 0x0bu &&
	       (msg_id == 0x5fe1u || msg_id == 0x5fe2u || msg_id == 0x5fe9u);
}

static inline uint8_t
venice_p174_recfull2_emit_cap(uint32_t raw_flags, uint8_t mod_id, uint16_t msg_id,
    uint8_t copy_len, uint8_t legacy_emit)
{
	if ((venice_p174_sanitize(raw_flags) & VENICE_P174_RECFULL2_5FE) != 0u &&
	    venice_p174_is_5fe_target(mod_id, msg_id)) {
		return copy_len <= VENICE_P174_RECFULL2_MAX_BYTES
		    ? copy_len : VENICE_P174_RECFULL2_MAX_BYTES;
	}
	return legacy_emit;
}

static inline void
venice_p174_capture_5fe9(struct venice_p174_recfull_5fe9_cap *cap,
    const uint8_t *wmi, uint16_t wmi_len, uint16_t start_off,
    uint32_t frame_base_ts, uint32_t rec_magic, uint32_t max_iters)
{
	if (cap == 0 || wmi == 0 || wmi_len < 8u || start_off >= wmi_len) {
		return;
	}
	if (cap->count >= VENICE_P174_RECFULL2_5FE9_SAMPLES) {
		return;
	}
	uint16_t tlv_len = venice_p174_r16_le(wmi + 4u);
	uint32_t avail = (uint32_t)(wmi_len - 8u);
	uint32_t pay_len = (tlv_len > 0u && (uint32_t)tlv_len < avail)
	    ? (uint32_t)tlv_len : avail;
	uint32_t pay_end = 8u + pay_len;
	uint32_t off = (uint32_t)start_off;
	for (uint32_t iter = 0u;
	     iter < max_iters && off <= pay_end && pay_end - off >= 12u &&
	     cap->count < VENICE_P174_RECFULL2_5FE9_SAMPLES;
	     iter++) {
		if (venice_p174_r32_le(wmi + off) == rec_magic) {
			uint32_t ts_ticks = venice_p174_r32_le(wmi + off + 4u);
			uint8_t plen = wmi[off + 8u];
			uint8_t mod_id = wmi[off + 9u];
			uint16_t msg_id = venice_p174_r16_le(wmi + off + 10u);
			uint32_t rem = pay_end - (off + 12u);
			if ((uint32_t)plen > rem) {
				break;
			}
			if (mod_id == 0x0bu && msg_id == 0x5fe9u) {
				uint8_t slot = cap->count;
				struct venice_p174_recfull_5fe9_entry *e = &cap->items[slot];
				e->captured = true;
				e->mod_id = mod_id;
				e->msg_id = msg_id;
				e->ts_ticks = ts_ticks;
				e->base_ts = frame_base_ts;
				e->plen = plen;
				e->pad[0] = 0u;
				e->pad[1] = 0u;
				uint8_t clen = plen <= VENICE_P174_RECFULL2_MAX_BYTES
				    ? plen : VENICE_P174_RECFULL2_MAX_BYTES;
				e->copy_len = clen;
				for (uint8_t bi = 0u; bi < clen; bi++) {
					e->body[bi] = wmi[off + 12u + bi];
				}
				for (uint8_t bi = clen; bi < VENICE_P174_RECFULL2_MAX_BYTES; bi++) {
					e->body[bi] = 0u;
				}
				cap->count = (uint8_t)(slot + 1u);
			}
			off += 12u + (uint32_t)plen;
			uint32_t pad = (4u - ((uint32_t)plen & 3u)) & 3u;
			if (pad != 0u && off <= pay_end && pay_end - off >= pad + 4u &&
			    venice_p174_r32_le(wmi + off) != rec_magic &&
			    venice_p174_r32_le(wmi + off + pad) == rec_magic) {
				off += pad;
			}
		} else {
			uint32_t adv = (off & 3u) != 0u ? (4u - (off & 3u)) : 4u;
			if (adv > pay_end - off) {
				break;
			}
			off += adv;
		}
	}
}

static inline bool
venice_p174_send_ind27(uint32_t fig_init_probe, uint32_t raw_flags)
{
	if (fig_init_probe == 3u) {
		return false;
	}
	if ((venice_p174_sanitize(raw_flags) & VENICE_P174_NO_IND27) != 0u) {
		return false;
	}
	return true;
}

#endif
