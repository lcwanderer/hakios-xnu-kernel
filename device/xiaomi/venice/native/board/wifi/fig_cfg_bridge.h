// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Fig v2 (17cb:1111, SoC 0x402b0200 rev 0) WLAN_CFG (0x23) state machine & encoder.
 * Directly matches drivers/venice-fig-wlan-cfg/{fig_cfg.h,fig_cfg.c} using
 * XNU's registered corecrypto SHA-256 (venice_fig_sha) so zero extra imports
 * are added to wifi.o. */
#ifndef VENICE_FIG_CFG_BRIDGE_H
#define VENICE_FIG_CFG_BRIDGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "fig_cfg_tables.h"

#define FIG_CFG_MAX_BYTES 589u

struct fig_peer {
	uint32_t boot, generation, node, port, service, version;
};

enum fig_phase {
	FIG_NEW, FIG_REGDB, FIG_BDF, FIG_M3, FIG_AUX, FIG_INIT_DONE, FIG_INI,
	FIG_PREPARE, FIG_WAIT_REPLY, FIG_CONFIGURED, FIG_CONSUMED, FIG_FAILED
};

struct fig_cfg {
	struct fig_peer peer;
	uint64_t features;
	uint16_t cap_txn, cfg_txn, result, error;
	enum fig_phase phase;
	int status;
};

enum fig_presence {
	FIG_HAVE_ID = 1, FIG_HAVE_LINK = 2, FIG_HAVE_REFILL = 4, FIG_HAVE_NAME = 8,
	FIG_HAVE_HOST = 16, FIG_HAVE_TARGET = 32, FIG_HAVE_SERVICES = 64,
	FIG_HAVE_SHADOW = 128, FIG_HAVE_ALL = 255
};

struct fig_provider {
	struct fig_peer ce_peer, shadow_peer, capabilities_peer;
	uint32_t pci_id, soc_version, revision, present;
	uint8_t direct_link, direct_refill, fresh_hal, has_name;
	uint32_t host_count, ce_count, svc_count, shadow_count;
	uint32_t host[9][8], ce[9][6], svc[18][3], shadow[38];
};

static inline bool
fig_cfg_same_peer(const struct fig_peer *p, const struct fig_peer *q)
{
	return p && q && p->boot && p->boot != UINT32_MAX && p->generation &&
	    p->generation != UINT32_MAX && p->node && p->node != UINT32_MAX &&
	    p->port && p->port != UINT32_MAX && p->service == 0x45u && p->version == 1u &&
	    p->boot == q->boot && p->generation == q->generation && p->node == q->node &&
	    p->port == q->port && p->service == q->service && p->version == q->version;
}

static inline int
fig_cfg_fail(struct fig_cfg *c, int code)
{
	if (c && c->phase != FIG_FAILED) {
		c->phase = FIG_FAILED;
		c->status = code;
	}
	return code;
}

static inline void
fig_cfg_abort(struct fig_cfg *c)
{
	(void)fig_cfg_fail(c, -ECANCELED);
}

static inline bool
fig_cfg_response_hdr(const uint8_t *p, size_t n, uint16_t id, uint16_t txn)
{
	return p && txn && n >= QMI_HEADER_SIZE && n <= QMI_HEADER_SIZE + 8192u &&
	    p[0] == QMI_RESPONSE && venice_fig_read16(p + 1) == txn &&
	    venice_fig_read16(p + 3) == id &&
	    venice_fig_read16(p + 5) == n - QMI_HEADER_SIZE;
}

static inline int
fig_cfg_cap(struct fig_cfg *c, const struct fig_peer *owner, const struct fig_peer *source,
    uint16_t expected, const void *frame, size_t bytes)
{
	const uint8_t *p = (const uint8_t *)frame;
	uint32_t seen[8] = { 0 };
	uint64_t features = 0u;
	if (!c || c->phase != FIG_NEW || !fig_cfg_same_peer(owner, source) ||
	    !fig_cfg_response_hdr(p, bytes, 0x24u, expected)) {
		return fig_cfg_fail(c, -EINVAL);
	}
	for (size_t i = QMI_HEADER_SIZE; i < bytes;) {
		if (bytes - i < 3u) return fig_cfg_fail(c, -EPROTO);
		uint8_t tag = p[i];
		uint32_t mask = 1u << (tag & 31u);
		size_t n = venice_fig_read16(p + i + 1u);
		i += 3u;
		if (n > bytes - i || (seen[tag >> 5] & mask)) return fig_cfg_fail(c, -EPROTO);
		seen[tag >> 5] |= mask;
		switch (tag) {
		case 2u:
			if (n != 4u || venice_fig_read16(p + i) || venice_fig_read16(p + i + 2u))
				return fig_cfg_fail(c, -EIO);
			break;
		case 0x10u: if (n != 8u) return fig_cfg_fail(c, -EPROTO); break;
		case 0x11u: case 0x12u: if (n != 4u) return fig_cfg_fail(c, -EPROTO); break;
		case 0x1au:
			if (n != 8u) return fig_cfg_fail(c, -EPROTO);
			memcpy(&features, p + i, 8u);
			break;
		case 0x1cu: if (n != 64u) return fig_cfg_fail(c, -EPROTO); break;
		case 0x29u: if (n != 1u || p[i] != 2u) return fig_cfg_fail(c, -EPROTO); break;
		case 0x2au: if (!n || p[i] > 16u || n != 1u + 57u * p[i]) return fig_cfg_fail(c, -EPROTO); break;
		default: break;
		}
		i += n;
	}
	if (!(seen[0] & (1u << 2)) || !(seen[1] & (1u << 9)) || !features) {
		return fig_cfg_fail(c, -EPROTO);
	}
	c->peer = *owner;
	c->cap_txn = expected;
	c->features = features;
	c->phase = FIG_REGDB;
	return 0;
}

static inline int
fig_cfg_checkpoint(struct fig_cfg *c, const struct fig_peer *peer,
    enum fig_phase stage, int service_status)
{
	if (!c || !fig_cfg_same_peer(&c->peer, peer) || c->phase != stage ||
	    stage < FIG_REGDB || stage > FIG_INI) {
		return fig_cfg_fail(c, -EINVAL);
	}
	if (service_status) {
		return fig_cfg_fail(c, service_status < 0 ? service_status : -EIO);
	}
	c->phase = (enum fig_phase)(stage + 1);
	if (stage == FIG_M3 && !(c->features & 4u)) {
		c->phase = FIG_INIT_DONE;
	}
	return 0;
}

static inline bool
fig_cfg_provider_valid(const struct fig_cfg *c, const struct fig_provider *v)
{
	if (!fig_cfg_same_peer(&c->peer, &v->ce_peer) ||
	    !fig_cfg_same_peer(&c->peer, &v->shadow_peer) ||
	    !fig_cfg_same_peer(&c->peer, &v->capabilities_peer) ||
	    v->present != FIG_HAVE_ALL ||
	    v->pci_id != 0x111117cbu || v->soc_version != 0x402b0200u || v->revision != 0u ||
	    v->fresh_hal != 1u || v->has_name > 1u || v->direct_link > 1u ||
	    v->direct_refill != ((c->features >> 7) & 1u) ||
	    v->host_count != 9u || v->ce_count != 9u ||
	    v->svc_count != 16u + 2u * v->direct_link ||
	    v->shadow_count != 35u + 2u * v->direct_link + v->direct_refill) {
		return false;
	}
	uint8_t digest[32] = { 0 };
	const uint8_t (*pin)[32] = fig_sha[v->direct_link];
	return venice_fig_sha((const uint8_t *)v->host, sizeof(v->host), digest, pin[0]) &&
	    venice_fig_sha((const uint8_t *)v->ce, sizeof(v->ce), digest, pin[1]) &&
	    venice_fig_sha((const uint8_t *)v->svc, v->svc_count * sizeof(v->svc[0]), digest, pin[2]) &&
	    venice_fig_sha((const uint8_t *)v->shadow, v->shadow_count * sizeof(v->shadow[0]), digest, pin[3u + v->direct_refill]);
}

static inline void
fig_cfg_fill_provider(const struct fig_peer *peer, uint8_t direct_link,
    uint8_t direct_refill, uint8_t has_name, struct fig_provider *out)
{
	bzero(out, sizeof(*out));
	direct_link = direct_link ? 1u : 0u;
	direct_refill = direct_refill ? 1u : 0u;
	has_name = has_name ? 1u : 0u;
	out->ce_peer = *peer;
	out->shadow_peer = *peer;
	out->capabilities_peer = *peer;
	out->pci_id = 0x111117cbu;
	out->soc_version = 0x402b0200u;
	out->revision = 0u;
	out->present = FIG_HAVE_ALL;
	out->direct_link = direct_link;
	out->direct_refill = direct_refill;
	out->fresh_hal = 1u;
	out->has_name = has_name;
	out->host_count = 9u;
	out->ce_count = 9u;
	memcpy(out->host, fig_tbl_host[direct_link], sizeof(out->host));
	memcpy(out->ce, fig_tbl_target[direct_link], sizeof(out->ce));
	if (direct_link) {
		out->svc_count = 18u;
		memcpy(out->svc, fig_tbl_svc_1, sizeof(fig_tbl_svc_1));
		if (direct_refill) {
			out->shadow_count = 38u;
			memcpy(out->shadow, fig_tbl_shadow_1_1, sizeof(fig_tbl_shadow_1_1));
		} else {
			out->shadow_count = 37u;
			memcpy(out->shadow, fig_tbl_shadow_1_0, sizeof(fig_tbl_shadow_1_0));
		}
	} else {
		out->svc_count = 16u;
		memcpy(out->svc, fig_tbl_svc_0, sizeof(fig_tbl_svc_0));
		if (direct_refill) {
			out->shadow_count = 36u;
			memcpy(out->shadow, fig_tbl_shadow_0_1, sizeof(fig_tbl_shadow_0_1));
		} else {
			out->shadow_count = 35u;
			memcpy(out->shadow, fig_tbl_shadow_0_0, sizeof(fig_tbl_shadow_0_0));
		}
	}
}

struct fig_cfg_wire_msg {
	struct fig_provider snapshot;
	char version[17], name[17];
};

static const struct qmi_elem_info fig_cfg_ce_ei[] = {
	{ QMI_UNSIGNED_4_BYTE,     1u, 4u, NO_ARRAY, 0u, 0u,  NULL },
	{ QMI_SIGNED_4_BYTE_ENUM,  1u, 4u, NO_ARRAY, 0u, 4u,  NULL },
	{ QMI_UNSIGNED_4_BYTE,     1u, 4u, NO_ARRAY, 0u, 8u,  NULL },
	{ QMI_UNSIGNED_4_BYTE,     1u, 4u, NO_ARRAY, 0u, 12u, NULL },
	{ QMI_UNSIGNED_4_BYTE,     1u, 4u, NO_ARRAY, 0u, 16u, NULL },
	{ .data_type = QMI_EOTI },
};

static const struct qmi_elem_info fig_cfg_svc_ei[] = {
	{ QMI_UNSIGNED_4_BYTE,     1u, 4u, NO_ARRAY, 0u, 0u, NULL },
	{ QMI_SIGNED_4_BYTE_ENUM,  1u, 4u, NO_ARRAY, 0u, 4u, NULL },
	{ QMI_UNSIGNED_4_BYTE,     1u, 4u, NO_ARRAY, 0u, 8u, NULL },
	{ .data_type = QMI_EOTI },
};

static const struct qmi_elem_info fig_cfg_shadow_ei[] = {
	{ QMI_UNSIGNED_4_BYTE,     1u, 4u, NO_ARRAY, 0u, 0u, NULL },
	{ .data_type = QMI_EOTI },
};

static const struct qmi_elem_info fig_cfg_req_ei[] = {
	{ QMI_STRING,    17u, 1u, NO_ARRAY,      0x10u, offsetof(struct fig_cfg_wire_msg, version), NULL },
	{ QMI_DATA_LEN,  1u,  1u, NO_ARRAY,      0x11u, offsetof(struct fig_cfg_wire_msg, snapshot.ce_count), NULL },
	{ QMI_STRUCT,    9u,  sizeof(((struct fig_provider *)0)->ce[0]), VAR_LEN_ARRAY, 0x11u, offsetof(struct fig_cfg_wire_msg, snapshot.ce), fig_cfg_ce_ei },
	{ QMI_DATA_LEN,  1u,  1u, NO_ARRAY,      0x12u, offsetof(struct fig_cfg_wire_msg, snapshot.svc_count), NULL },
	{ QMI_STRUCT,    18u, sizeof(((struct fig_provider *)0)->svc[0]), VAR_LEN_ARRAY, 0x12u, offsetof(struct fig_cfg_wire_msg, snapshot.svc), fig_cfg_svc_ei },
	{ QMI_DATA_LEN,  1u,  1u, NO_ARRAY,      0x17u, offsetof(struct fig_cfg_wire_msg, snapshot.shadow_count), NULL },
	{ QMI_STRUCT,    38u, sizeof(((struct fig_provider *)0)->shadow[0]), VAR_LEN_ARRAY, 0x17u, offsetof(struct fig_cfg_wire_msg, snapshot.shadow), fig_cfg_shadow_ei },
	{ QMI_OPT_FLAG,  1u,  1u, NO_ARRAY,      0x19u, offsetof(struct fig_cfg_wire_msg, snapshot.has_name), NULL },
	{ QMI_STRING,    17u, 1u, NO_ARRAY,      0x19u, offsetof(struct fig_cfg_wire_msg, name), NULL },
	{ .data_type = QMI_EOTI },
};

static const struct qmi_elem_info fig_cfg_reply_ei[] = {
	{ QMI_STRUCT, 1u, sizeof(struct qmi_response_type_v01), NO_ARRAY, 2u, 0u, qmi_response_type_v01_ei },
	{ .data_type = QMI_EOTI },
};

static inline int
fig_cfg_encode(struct fig_cfg *c, const struct fig_peer *peer,
    const struct fig_provider *provider, uint16_t txn, void *out, size_t capacity)
{
	if (!c || c->phase != FIG_PREPARE || !fig_cfg_same_peer(&c->peer, peer) ||
	    !txn || txn == c->cap_txn || !provider || !out) {
		return fig_cfg_fail(c, -EINVAL);
	}
	struct fig_cfg_wire_msg request = {
		.snapshot = *provider,
		.version = "5.2.1.170F",
		.name = "FIG_V2",
	};
	const struct fig_provider *v = &request.snapshot;
	if (!fig_cfg_provider_valid(c, v)) {
		return fig_cfg_fail(c, -EPROTO);
	}
	size_t expected = 7u + 13u + 4u + 20u * 9u + 4u + 12u * v->svc_count +
	    4u + 4u * v->shadow_count + 9u * v->has_name;
	if (capacity < expected || expected > FIG_CFG_MAX_BYTES) {
		return fig_cfg_fail(c, -EMSGSIZE);
	}
	int n = hakios_qmi_encode(QMI_REQUEST, 0x23u, txn, fig_cfg_req_ei,
	    &request, out, expected);
	if (n != (int)expected) {
		memset(out, 0, expected);
		return fig_cfg_fail(c, n < 0 ? n : -EPROTO);
	}
	c->cfg_txn = txn;
	c->phase = FIG_WAIT_REPLY;
	return n;
}

static inline int
fig_cfg_result(struct fig_cfg *c, const struct fig_peer *source,
    const void *frame, size_t bytes)
{
	const uint8_t *p = (const uint8_t *)frame;
	if (!c || c->phase != FIG_WAIT_REPLY || !fig_cfg_same_peer(&c->peer, source) ||
	    !fig_cfg_response_hdr(p, bytes, 0x23u, c->cfg_txn) ||
	    bytes != 14u || p[7] != 2u || venice_fig_read16(p + 8u) != 4u) {
		return fig_cfg_fail(c, -EPROTO);
	}
	struct qmi_response_type_v01 reply = { .result = UINT16_MAX, .error = UINT16_MAX };
	if (hakios_qmi_decode(p, bytes, fig_cfg_reply_ei, &reply) != (int)bytes) {
		return fig_cfg_fail(c, -EPROTO);
	}
	c->result = reply.result;
	c->error = reply.error;
	if (reply.result || reply.error) {
		return fig_cfg_fail(c, -EIO);
	}
	c->phase = FIG_CONFIGURED;
	return 0;
}

static inline int
fig_cfg_consume(struct fig_cfg *c, const struct fig_peer *peer)
{
	if (!c || c->phase != FIG_CONFIGURED || !fig_cfg_same_peer(&c->peer, peer) ||
	    !c->cfg_txn || !c->cap_txn || c->status || c->result || c->error) {
		return fig_cfg_fail(c, -EPROTO);
	}
	c->phase = FIG_CONSUMED;
	return 0;
}

#endif /* VENICE_FIG_CFG_BRIDGE_H */
