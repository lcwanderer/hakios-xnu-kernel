/* SPDX-License-Identifier: APSL-2.0 */
/* Venice Fig 0x25. Memory-only validation, no transport or VFS dependencies.
 * The profile is a set of evidence, never an inferred board or locale.
 * Caller owns two immutable images and disjoint, non-DMA scratch space.
 * No public/exported entry. Live WLFW stops at TARGET_CAP. */
#ifndef VENICE_FIG_CODEC_H
#define VENICE_FIG_CODEC_H

#include <libkern/crypto/crypto_internal.h>
#include "venice_fig_pins.h"

enum {
	VENICE_FIG_REG_BYTES = 24278,
	VENICE_FIG_ELF_BYTES = 147164,
	VENICE_FIG_FRAMES = 28,
	VENICE_FIG_WIRE_MAX = 7 + 0x1826,
};
_Static_assert(VENICE_WLFW_BDF_CHUNK_MAX == 6144 &&
    sizeof(struct venice_wlfw_bdf_dl_req) == 0x1824 &&
    offsetof(struct venice_wlfw_bdf_dl_req, total_size) == 12 &&
    offsetof(struct venice_wlfw_bdf_dl_req, data) == 32 &&
    offsetof(struct venice_wlfw_bdf_dl_req, bdf_type) == 6179, "Fig request ABI");
_Static_assert(sizeof(struct venice_wlfw_bdf_dl_resp) == 24 &&
    offsetof(struct venice_wlfw_bdf_dl_resp, config) == 8 &&
    offsetof(struct venice_wlfw_bdf_dl_resp, trim) == 17, "Fig reply ABI");

struct venice_fig_profile {
	uint32_t chip, soc, board;
	uint16_t vendor, device;
	bool project_is_2, region_is_not_1;
	bool verified_cap, chip_present, soc_present, direct_cx_2;
	bool dt_verified, board_source_fw, no_name_override;
	bool board_field_valid, board_present; /* valid includes verified absence */
	bool inputs_ready, extra_required, fault;
};
struct venice_fig_work {
	struct venice_wlfw_bdf_dl_req req;
	uint8_t wire[VENICE_FIG_WIRE_MAX];
};
/* Only public identity digests. Published atomically as a logical result
 * after the complete pair and all frames have been checked. */
struct venice_fig_summary {
	uint8_t frames[VENICE_FIG_FRAMES][32];
	uint32_t count, wire_bytes;
};
enum venice_fig_result {
	VENICE_FIG_OK, VENICE_FIG_RESOURCE, VENICE_FIG_PROFILE, VENICE_FIG_CONTENT,
	VENICE_FIG_FRAME, VENICE_FIG_PEER, VENICE_FIG_TRANSACTION, VENICE_FIG_WIRE,
	VENICE_FIG_REJECTED, VENICE_FIG_CONFIG, VENICE_FIG_TRIM, VENICE_FIG_RADIO_OFF,
	VENICE_FIG_HW_XPA, VENICE_FIG_CALDB, VENICE_FIG_CONFIG_UNKNOWN,
};

/* Common result is invalid unless the verified input establishes every
 * predicate. R721 reports no 0x11, and the actual CNSS DT has neither
 * qcom,board-id-src nor bdf-names. cnss2.ko +0x311a8 then selects 0xff.
 * This does not permit another board/region or infer a missing CAP. */
static bool
venice_fig_resolve(const struct venice_fig_profile *p, uint32_t *file_id)
{
	if (!p || !file_id || !p->inputs_ready || p->extra_required || p->fault ||
	    p->vendor != 0x17cbu || p->device != 0x1111u ||
	    !p->project_is_2 || !p->region_is_not_1 || !p->verified_cap ||
	    !p->chip_present || p->chip != 2u || !p->soc_present || p->soc != 0x402b0200u ||
	    !p->direct_cx_2 || !p->dt_verified || !p->board_source_fw ||
	    !p->no_name_override || !p->board_field_valid) return false;
	if (p->board_present ? p->board != 0xffu : p->board != 0u) return false;
	*file_id = p->board_present ? p->board : 0xffu;
	return true;
}

static bool
venice_fig_sha(const uint8_t *data, size_t size, uint8_t out[32], const uint8_t pin[32])
{
	/* Use XNU's registered corecrypto implementation. A missing provider
	 * cannot be treated as an identity check. */
	if (!g_crypto_funcs || !g_crypto_funcs->ccdigest_fn ||
	    !g_crypto_funcs->ccsha256_di || g_crypto_funcs->ccsha256_di->output_size != 32u)
		return false;
	g_crypto_funcs->ccdigest_fn(g_crypto_funcs->ccsha256_di, size, data, out);
	return !memcmp(out, pin, 32u);
}

static __attribute__((noinline)) enum venice_fig_result
venice_fig_summarize_pins(const struct venice_fig_profile *profile,
    const uint8_t *reg, size_t reg_n, const uint8_t *elf, size_t elf_n,
    struct venice_fig_work *work, struct venice_fig_summary *sum,
    const uint8_t *reg_pin, const uint8_t reg_frames_pin[4][32])
{
	enum venice_fig_result status = VENICE_FIG_RESOURCE;
	uint32_t id;
	uint8_t digest[32] = {0};
	if (sum) bzero(sum, sizeof(*sum));
	if (!work) return status;
	bzero(work, sizeof(*work));
	if (!sum || !reg || !elf) return status;
	if (!venice_fig_resolve(profile, &id)) return VENICE_FIG_PROFILE;
	if (reg_n != VENICE_FIG_REG_BYTES || elf_n != VENICE_FIG_ELF_BYTES ||
	    !venice_fig_sha(reg, reg_n, digest, reg_pin ? reg_pin : venice_fig_files_sha[0]) ||
	    !venice_fig_sha(elf, elf_n, digest, venice_fig_files_sha[1]))
		return VENICE_FIG_CONTENT;
	status = VENICE_FIG_FRAME;
	for (unsigned file = 0; file != 2u; ++file) {
		const uint8_t *src = file ? elf : reg;
		uint32_t remaining = (uint32_t)(file ? elf_n : reg_n);
		for (uint32_t seg = 0; remaining; ++seg) {
			uint32_t chunk = remaining > VENICE_WLFW_BDF_CHUNK_MAX ?
			    VENICE_WLFW_BDF_CHUNK_MAX : remaining;
			struct venice_wlfw_bdf_dl_req *r = &work->req;
			if (sum->count >= VENICE_FIG_FRAMES) goto out;
			bzero(r, sizeof(*r));
			r->valid = r->file_id_type_valid = r->total_size_valid = 1u;
			r->seg_id_valid = r->data_valid = r->end_valid = r->bdf_type_valid = 1u;
			r->file_id_type = (int32_t)id;
			r->total_size = remaining; /* cnss2 +0x32104, decremented at +0x321c4 */
			r->seg_id = seg;
			r->data_len = chunk;
			memcpy(r->data, src, chunk);
			r->end = remaining == chunk;
			r->bdf_type = file ? VENICE_WLFW_BDF_TYPE_ELF : VENICE_WLFW_BDF_TYPE_REGDB;
			/* Deterministic fixture-only transaction labels. No live QMI handle. */
			int n = hakios_qmi_encode(QMI_REQUEST, VENICE_WLFW_MSG_BDF_DL,
			    (uint16_t)(sum->count + 1u), venice_wlfw_bdf_dl_req_ei, r,
			    work->wire, sizeof(work->wire));
			const uint8_t *frame_pin = (!file && reg_frames_pin && sum->count < 4u)
			    ? reg_frames_pin[sum->count] : venice_fig_frames_sha[sum->count];
			if (n != (int)(45u + chunk) || n > VENICE_FIG_WIRE_MAX ||
			    !venice_fig_sha(work->wire, (size_t)n, sum->frames[sum->count],
			    frame_pin)) goto out;
			++sum->count;
			sum->wire_bytes += (uint32_t)n;
			remaining -= chunk;
			src += chunk;
		}
	}
	if (sum->count == VENICE_FIG_FRAMES &&
	    sum->wire_bytes == VENICE_FIG_REG_BYTES + VENICE_FIG_ELF_BYTES + VENICE_FIG_FRAMES * 45u)
		status = VENICE_FIG_OK;
out:
	if (status != VENICE_FIG_OK) bzero(sum, sizeof(*sum));
	bzero(work, sizeof(*work));
	return status;
}

static __attribute__((used,noinline)) enum venice_fig_result
venice_fig_summarize(const struct venice_fig_profile *profile,
    const uint8_t *reg, size_t reg_n, const uint8_t *elf, size_t elf_n,
    struct venice_fig_work *work, struct venice_fig_summary *sum)
{
	return venice_fig_summarize_pins(profile, reg, reg_n, elf, elf_n, work, sum, NULL, NULL);
}

struct venice_fig_envelope {
	uint32_t from_node, from_port, to_node, to_port, expected_local;
	uint16_t expected_txn;
	bool pending, in_time, healthy;
};

static uint16_t
venice_fig_read16(const uint8_t *p)
{
	return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

/* Separate, one-use offline reply classifier. Optional settings, even
 * zero-valued ones, stop processing. No reply causes a follow-up request. */
static __attribute__((used,noinline)) enum venice_fig_result
venice_fig_check_reply(struct venice_fig_envelope *meta, const uint8_t *wire, size_t len)
{
	struct venice_wlfw_bdf_dl_resp response = {0};
	unsigned seen = 0;
	if (!meta || !meta->pending) return VENICE_FIG_TRANSACTION;
	meta->pending = false;
	if (!meta->healthy || !meta->in_time || !meta->expected_txn) return VENICE_FIG_TRANSACTION;
	if (meta->from_node != 7u || meta->from_port != 1u || meta->to_node != 1u ||
	    !meta->expected_local || meta->to_port != meta->expected_local) return VENICE_FIG_PEER;
	if (!wire || len < 14u || len > 29u || wire[0] != QMI_RESPONSE ||
	    venice_fig_read16(wire + 3) != VENICE_WLFW_MSG_BDF_DL ||
	    venice_fig_read16(wire + 5) != len - 7u) return VENICE_FIG_WIRE;
	if (venice_fig_read16(wire + 1) != meta->expected_txn) return VENICE_FIG_TRANSACTION;
	for (size_t off = 7; off < len;) {
		if (len - off < 3u) return VENICE_FIG_WIRE;
		uint8_t tag = wire[off];
		unsigned expected = tag == 2u ? 4u : tag == 0x10u ? 8u : tag == 0x11u ? 1u : 0u;
		size_t n = venice_fig_read16(wire + off + 1u);
		off += 3u;
		if (!expected || n != expected || n > len - off || (seen & (1u << tag))) return VENICE_FIG_WIRE;
		seen |= 1u << tag;
		off += n;
	}
	if (!(seen & (1u << 2)) || hakios_qmi_decode(wire, len, venice_wlfw_bdf_dl_resp_ei,
	    &response) != (int)len) return VENICE_FIG_WIRE;
	if (response.resp.result || response.resp.error) return VENICE_FIG_REJECTED;
	if (response.config_valid && (response.config & 4u)) return VENICE_FIG_RADIO_OFF;
	if (response.trim_valid) return VENICE_FIG_TRIM;
	if (!response.config_valid) return VENICE_FIG_OK;
	if (response.config == 1u) return VENICE_FIG_HW_XPA;
	if (response.config == 2u) return VENICE_FIG_CALDB;
	if (response.config & ~7ULL) return VENICE_FIG_CONFIG_UNKNOWN;
	return VENICE_FIG_CONFIG; /* explicit 0 or multiple settings */
}
#endif
