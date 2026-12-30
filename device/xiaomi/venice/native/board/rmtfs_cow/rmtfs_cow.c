/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * rmtfs_cow.c -- Strictly read-only EFS RMTFS (0x0e) RAM-CoW server and
 * SERVREG_LOC / pd-mapper (0x42) service registry.
 */
#include "rmtfs_cow.h"

static bool cell_streq_n(const char *a, const char *b, size_t max_len)
{
	for (size_t i = 0; i < max_len; i++) {
		if (a[i] != b[i]) {
			return false;
		}
		if (a[i] == '\0') {
			return true;
		}
	}
	return true;
}

static bool rmtfs_map_path(const uint8_t *raw, uint32_t len, enum rmtfs_part_id *out)
{
	static const char *const k_paths[RMTFS_MAX_PARTITIONS] = {
		"/boot/modem_fs1",
		"/boot/modem_fs2",
		"/boot/modem_fsg",
		"/boot/modem_fsc"
	};
	char tmp[RMTFS_PATH_MAX];
	uint32_t n = len;

	if (!raw || len == 0u || len >= RMTFS_PATH_MAX) {
		return false;
	}
	/* Trim optional trailing NUL byte sent by some modem builds */
	while (n > 0u && raw[n - 1u] == '\0') {
		n--;
	}
	if (n == 0u) {
		return false;
	}
	cell_memcpy(tmp, raw, n);
	tmp[n] = '\0';

	for (uint32_t i = 0u; i < RMTFS_MAX_PARTITIONS; i++) {
		if (cell_streq_n(tmp, k_paths[i], RMTFS_PATH_MAX)) {
			*out = (enum rmtfs_part_id)i;
			return true;
		}
	}
	return false;
}

int rmtfs_init(struct rmtfs_server *srv, const struct rmtfs_ro_backing *ro,
	       uint8_t *carveout, uint32_t carveout_size, uint64_t carveout_pa,
	       bool ram_cow_enabled)
{
	if (!srv || !ro || !ro->read_sectors || !carveout || carveout_size == 0u) {
		return CELL_EINVAL;
	}
	if (carveout_size > VENICE_RMTFS_CARVEOUT_SIZE) {
		return CELL_EINVAL;
	}
	cell_memset(srv, 0, sizeof(*srv));
	srv->backing = *ro;
	srv->carveout = carveout;
	srv->carveout_size = carveout_size;
	srv->carveout_pa = carveout_pa;
	srv->ram_cow_enabled = ram_cow_enabled;
	srv->next_caller_id = 1u;
	return CELL_OK;
}

int rmtfs_flush_backing(struct rmtfs_server *srv)
{
	if (srv) {
		srv->stats.backing_write_refused++;
	}
	/* HARDWARE RED LINE: never write to physical UFS EFS partitions. */
	return CELL_EROFS;
}

int rmtfs_write_backing(struct rmtfs_server *srv, enum rmtfs_part_id part,
			uint32_t sector, uint32_t count, const uint8_t *src)
{
	(void)part;
	(void)sector;
	(void)count;
	(void)src;
	if (srv) {
		srv->stats.backing_write_refused++;
	}
	return CELL_EROFS;
}

int rmtfs_erase_backing(struct rmtfs_server *srv, enum rmtfs_part_id part,
			uint32_t sector, uint32_t count)
{
	(void)part;
	(void)sector;
	(void)count;
	if (srv) {
		srv->stats.backing_write_refused++;
	}
	return CELL_EROFS;
}

int rmtfs_discard_backing(struct rmtfs_server *srv, enum rmtfs_part_id part,
			  uint32_t sector, uint32_t count)
{
	(void)part;
	(void)sector;
	(void)count;
	if (srv) {
		srv->stats.backing_write_refused++;
	}
	return CELL_EROFS;
}

static struct rmtfs_cow_slot *cow_find(struct rmtfs_server *srv,
				       enum rmtfs_part_id part, uint32_t sector)
{
	for (uint32_t i = 0u; i < RMTFS_MAX_COW_SECTORS; i++) {
		if (srv->cow[i].valid &&
		    srv->cow[i].part_id == (uint8_t)part &&
		    srv->cow[i].sector == sector) {
			return &srv->cow[i];
		}
	}
	return NULL;
}

static int cow_store(struct rmtfs_server *srv, enum rmtfs_part_id part,
		     uint32_t sector, const uint8_t *src)
{
	struct rmtfs_cow_slot *slot = cow_find(srv, part, sector);
	if (slot) {
		cell_memcpy(slot->data, src, RMTFS_SECTOR_SIZE);
		return CELL_OK;
	}
	for (uint32_t i = 0u; i < RMTFS_MAX_COW_SECTORS; i++) {
		if (!srv->cow[i].valid) {
			srv->cow[i].valid = true;
			srv->cow[i].part_id = (uint8_t)part;
			srv->cow[i].sector = sector;
			cell_memcpy(srv->cow[i].data, src, RMTFS_SECTOR_SIZE);
			srv->stats.dirty_sectors++;
			return CELL_OK;
		}
	}
	srv->stats.cow_evict_rejects++;
	return CELL_ENOSPC;
}

static struct rmtfs_open_handle *find_handle(struct rmtfs_server *srv, uint32_t caller_id)
{
	for (uint32_t i = 0u; i < RMTFS_MAX_PARTITIONS; i++) {
		if (srv->handles[i].open && srv->handles[i].caller_id == caller_id) {
			return &srv->handles[i];
		}
	}
	return NULL;
}

static int rmtfs_do_rw_iovec(struct rmtfs_server *srv, const struct cell_qmi_hdr *h,
			     const uint8_t *req, uint32_t req_len,
			     struct cell_qmi_writer *w)
{
	struct cell_qmi_tlv t_cid, t_dir, t_iov;
	uint32_t caller_id;
	uint8_t direction;
	struct rmtfs_open_handle *oh;
	uint8_t count;
	uint32_t max_sec;
	uint16_t err = QMI_ERR_NONE;

	(void)h;
	if (cell_qmi_find_tlv(req, req_len, RMTFS_TLV_RW_CALLER_ID, &t_cid) != CELL_OK ||
	    t_cid.len != 4u ||
	    cell_qmi_find_tlv(req, req_len, RMTFS_TLV_RW_DIRECTION, &t_dir) != CELL_OK ||
	    t_dir.len != 1u ||
	    cell_qmi_find_tlv(req, req_len, RMTFS_TLV_RW_IOVEC, &t_iov) != CELL_OK ||
	    t_iov.len < 1u) {
		return cell_qmi_writer_result(w, QMI_RESULT_FAILURE, QMI_ERR_MISSING_ARG);
	}

	caller_id = cell_rd_le32(t_cid.val);
	direction = t_dir.val[0];
	oh = find_handle(srv, caller_id);
	if (!oh) {
		return cell_qmi_writer_result(w, QMI_RESULT_FAILURE, QMI_ERR_INVALID_ARG);
	}
	if (direction > 1u) {
		return cell_qmi_writer_result(w, QMI_RESULT_FAILURE, QMI_ERR_INVALID_ARG);
	}

	count = t_iov.val[0];
	if (count == 0u || count > RMTFS_MAX_IOVEC ||
	    (uint32_t)t_iov.len != 1u + (uint32_t)count * 12u) {
		srv->stats.bounds_rejected++;
		return cell_qmi_writer_result(w, QMI_RESULT_FAILURE, QMI_ERR_MALFORMED_MSG);
	}

	max_sec = srv->backing.sector_count[oh->part];

	/* First pass: validate ALL iovecs strictly before modifying carveout/CoW */
	for (uint32_t i = 0u; i < count; i++) {
		const uint8_t *e = t_iov.val + 1u + i * 12u;
		uint32_t sec = cell_rd_le32(e + 0);
		uint32_t nsec = cell_rd_le32(e + 4);
		uint32_t phys_off = cell_rd_le32(e + 8);
		uint64_t bytes;

		if (nsec == 0u || sec > max_sec || nsec > max_sec - sec) {
			srv->stats.bounds_rejected++;
			return cell_qmi_writer_result(w, QMI_RESULT_FAILURE, QMI_ERR_INVALID_ARG);
		}
		bytes = (uint64_t)nsec * (uint64_t)RMTFS_SECTOR_SIZE;
		if (phys_off > srv->carveout_size || bytes > (uint64_t)(srv->carveout_size - phys_off)) {
			srv->stats.bounds_rejected++;
			return cell_qmi_writer_result(w, QMI_RESULT_FAILURE, QMI_ERR_INVALID_ARG);
		}
	}

	if (direction == 1u) {
		/* WRITE request: STRICTLY RAM CoW or hard deny. Zero UFS writes! */
		if (!srv->ram_cow_enabled) {
			srv->stats.backing_write_refused++;
			return cell_qmi_writer_result(w, QMI_RESULT_FAILURE, QMI_ERR_ACCESS_DENIED);
		}
		srv->stats.cow_writes++;
		for (uint32_t i = 0u; i < count; i++) {
			const uint8_t *e = t_iov.val + 1u + i * 12u;
			uint32_t sec = cell_rd_le32(e + 0);
			uint32_t nsec = cell_rd_le32(e + 4);
			uint32_t phys_off = cell_rd_le32(e + 8);
			for (uint32_t s = 0u; s < nsec; s++) {
				int rc = cow_store(srv, oh->part, sec + s,
						   srv->carveout + phys_off + s * RMTFS_SECTOR_SIZE);
				if (rc != CELL_OK) {
					err = QMI_ERR_NO_MEMORY;
					return cell_qmi_writer_result(w, QMI_RESULT_FAILURE, err);
				}
				srv->stats.cow_write_sectors++;
			}
		}
		return cell_qmi_writer_result(w, QMI_RESULT_SUCCESS, QMI_ERR_NONE);
	}

	/* READ request: serve from RAM CoW overlay where dirty, else RO backing */
	srv->stats.reads++;
	for (uint32_t i = 0u; i < count; i++) {
		const uint8_t *e = t_iov.val + 1u + i * 12u;
		uint32_t sec = cell_rd_le32(e + 0);
		uint32_t nsec = cell_rd_le32(e + 4);
		uint32_t phys_off = cell_rd_le32(e + 8);
		for (uint32_t s = 0u; s < nsec; s++) {
			uint8_t *dst = srv->carveout + phys_off + s * RMTFS_SECTOR_SIZE;
			struct rmtfs_cow_slot *slot = cow_find(srv, oh->part, sec + s);
			if (slot) {
				cell_memcpy(dst, slot->data, RMTFS_SECTOR_SIZE);
				srv->stats.cow_read_hits++;
			} else {
				int rc = srv->backing.read_sectors(srv->backing.ctx, oh->part,
								   sec + s, 1u, dst, RMTFS_SECTOR_SIZE);
				if (rc != CELL_OK) {
					return cell_qmi_writer_result(w, QMI_RESULT_FAILURE, QMI_ERR_INTERNAL);
				}
			}
			srv->stats.read_sectors++;
		}
	}
	return cell_qmi_writer_result(w, QMI_RESULT_SUCCESS, QMI_ERR_NONE);
}

int rmtfs_handle_qmi(struct rmtfs_server *srv, const uint8_t *req, uint32_t req_len,
		     uint8_t *resp, uint32_t resp_cap, uint32_t *resp_len)
{
	struct cell_qmi_hdr h;
	struct cell_qmi_reader rd;
	struct cell_qmi_writer w;
	int rc;

	if (!srv || !req || !resp || !resp_len) {
		return CELL_EINVAL;
	}
	rc = cell_qmi_decode_hdr(req, req_len, &h, &rd);
	if (rc != CELL_OK) {
		return rc;
	}
	if (h.type != QMI_TYPE_REQUEST) {
		return CELL_EPROTO;
	}

	cell_qmi_writer_init(&w, resp, resp_cap, QMI_TYPE_RESPONSE, h.txn_id, h.msg_id);

	switch (h.msg_id) {
	case QMI_RMTFS_OPEN_REQ: {
		struct cell_qmi_tlv t_path;
		enum rmtfs_part_id part;
		if (cell_qmi_find_tlv(req, req_len, RMTFS_TLV_PATH, &t_path) != CELL_OK) {
			cell_qmi_writer_result(&w, QMI_RESULT_FAILURE, QMI_ERR_MISSING_ARG);
			break;
		}
		if (!rmtfs_map_path(t_path.val, t_path.len, &part)) {
			srv->stats.path_rejected++;
			cell_qmi_writer_result(&w, QMI_RESULT_FAILURE, QMI_ERR_INVALID_ARG);
			break;
		}
		if (!srv->handles[part].open) {
			srv->handles[part].open = true;
			srv->handles[part].part = part;
			srv->handles[part].caller_id = srv->next_caller_id++;
			if (srv->next_caller_id == 0u) {
				srv->next_caller_id = 1u;
			}
		}
		srv->stats.opens++;
		cell_qmi_writer_result(&w, QMI_RESULT_SUCCESS, QMI_ERR_NONE);
		cell_qmi_writer_u32(&w, RMTFS_TLV_OPEN_CALLER_ID, srv->handles[part].caller_id);
		break;
	}
	case QMI_RMTFS_CLOSE_REQ: {
		struct cell_qmi_tlv t_cid;
		struct rmtfs_open_handle *oh;
		if (cell_qmi_find_tlv(req, req_len, RMTFS_TLV_CALLER_ID, &t_cid) != CELL_OK ||
		    t_cid.len != 4u) {
			cell_qmi_writer_result(&w, QMI_RESULT_FAILURE, QMI_ERR_MISSING_ARG);
			break;
		}
		oh = find_handle(srv, cell_rd_le32(t_cid.val));
		if (!oh) {
			cell_qmi_writer_result(&w, QMI_RESULT_FAILURE, QMI_ERR_INVALID_ARG);
			break;
		}
		oh->open = false;
		oh->caller_id = 0u;
		srv->stats.closes++;
		cell_qmi_writer_result(&w, QMI_RESULT_SUCCESS, QMI_ERR_NONE);
		break;
	}
	case QMI_RMTFS_RW_IOVEC_REQ:
		(void)rmtfs_do_rw_iovec(srv, &h, req, req_len, &w);
		break;
	case QMI_RMTFS_ALLOC_BUFF_REQ: {
		struct cell_qmi_tlv t_sz;
		uint32_t want;
		if (cell_qmi_find_tlv(req, req_len, RMTFS_TLV_ALLOC_BUFF_SIZE, &t_sz) != CELL_OK ||
		    t_sz.len != 4u) {
			cell_qmi_writer_result(&w, QMI_RESULT_FAILURE, QMI_ERR_MISSING_ARG);
			break;
		}
		want = cell_rd_le32(t_sz.val);
		if (want == 0u || want > srv->carveout_size) {
			srv->stats.bounds_rejected++;
			cell_qmi_writer_result(&w, QMI_RESULT_FAILURE, QMI_ERR_NO_MEMORY);
			break;
		}
		cell_qmi_writer_result(&w, QMI_RESULT_SUCCESS, QMI_ERR_NONE);
		cell_qmi_writer_u64(&w, 0x10u, srv->carveout_pa);
		cell_qmi_writer_u32(&w, 0x11u, srv->carveout_size);
		break;
	}
	case QMI_RMTFS_GET_DEV_ERROR_REQ:
		cell_qmi_writer_result(&w, QMI_RESULT_SUCCESS, QMI_ERR_NONE);
		cell_qmi_writer_u8(&w, RMTFS_TLV_DEV_ERROR, 0u);
		break;
	default:
		cell_qmi_writer_result(&w, QMI_RESULT_FAILURE, QMI_ERR_NOT_SUPPORTED);
		break;
	}
	return cell_qmi_writer_finish(&w, resp_len);
}

/* ---- SERVREG_LOC / pd-mapper (0x42) ---- */

static void pd_copy_str(char dst[PD_MAPPER_STR_MAX], const char *src)
{
	size_t n = cell_strnlen(src, PD_MAPPER_STR_MAX - 1u);
	cell_memcpy(dst, src, n);
	dst[n] = '\0';
}

void pd_mapper_init_venice_v4(struct pd_mapper_registry *reg)
{
	static const struct {
		const char *svc;
		const char *dom;
		uint32_t    inst;
	} k_defaults[] = {
#include "venice_pd_table.inc"
	};
	_Static_assert(sizeof(k_defaults) / sizeof(k_defaults[0]) == PD_MAPPER_MAX_DOMAINS,
	               "All verified service/domain pairs must fit the registry");
	if (!reg) {
		return;
	}
	cell_memset(reg, 0, sizeof(*reg));
	for (uint32_t i = 0u; i < (uint32_t)(sizeof(k_defaults) / sizeof(k_defaults[0])); i++) {
		pd_copy_str(reg->entries[i].service_name, k_defaults[i].svc);
		pd_copy_str(reg->entries[i].domain_path, k_defaults[i].dom);
		reg->entries[i].instance_id = k_defaults[i].inst;
		reg->entries[i].service_data_valid = 0u;
		reg->entries[i].service_data = 0u;
		reg->count++;
	}
}

static bool json_extract_str(const char *js, uint32_t jlen, const char *key,
			     char out[PD_MAPPER_STR_MAX])
{
	size_t klen = cell_strnlen(key, 32u);
	if (jlen < klen + 4u) {
		return false;
	}
	for (uint32_t i = 0u; i + klen + 2u < jlen; i++) {
		if (js[i] == '"' && cell_memcmp(js + i + 1u, key, klen) == 0 &&
		    js[i + 1u + klen] == '"') {
			uint32_t p = i + (uint32_t)klen + 2u;
			while (p < jlen && (js[p] == ' ' || js[p] == '\t' || js[p] == ':')) {
				p++;
			}
			if (p >= jlen || js[p] != '"') {
				return false;
			}
			p++;
			uint32_t n = 0u;
			while (p < jlen && js[p] != '"') {
				if (n + 1u >= PD_MAPPER_STR_MAX || js[p] == '\0') {
					return false;
				}
				out[n++] = js[p++];
			}
			if (p >= jlen || js[p] != '"' || n == 0u) {
				return false;
			}
			out[n] = '\0';
			return true;
		}
	}
	return false;
}

static bool json_extract_u32(const char *js, uint32_t jlen, const char *key, uint32_t *out)
{
	size_t klen = cell_strnlen(key, 32u);
	if (jlen < klen + 3u) {
		return false;
	}
	for (uint32_t i = 0u; i + klen + 2u < jlen; i++) {
		if (js[i] == '"' && cell_memcmp(js + i + 1u, key, klen) == 0 &&
		    js[i + 1u + klen] == '"') {
			uint32_t p = i + (uint32_t)klen + 2u;
			while (p < jlen && (js[p] == ' ' || js[p] == '\t' || js[p] == ':')) {
				p++;
			}
			if (p >= jlen || js[p] < '0' || js[p] > '9') {
				return false;
			}
			uint64_t acc = 0u;
			while (p < jlen && js[p] >= '0' && js[p] <= '9') {
				acc = acc * 10u + (uint64_t)(js[p] - '0');
				if (acc > 0xffffffffULL) {
					return false;
				}
				p++;
			}
			*out = (uint32_t)acc;
			return true;
		}
	}
	return false;
}

int pd_mapper_parse_json_entry(const char *json, uint32_t json_len,
			       struct pd_domain_entry *out)
{
	uint32_t inst = 0u;
	if (!json || !out || json_len == 0u || json_len > 2048u) {
		return CELL_EINVAL;
	}
	cell_memset(out, 0, sizeof(*out));
	if (!json_extract_str(json, json_len, "service", out->service_name) ||
	    !json_extract_str(json, json_len, "domain", out->domain_path)) {
		return CELL_EBADMSG;
	}
	if (json_extract_u32(json, json_len, "instance", &inst)) {
		out->instance_id = inst;
	}
	return CELL_OK;
}

uint32_t pd_mapper_lookup(const struct pd_mapper_registry *reg,
			  const char *service_name,
			  const struct pd_domain_entry **out_matches,
			  uint32_t max_matches)
{
	uint32_t found = 0u;
	if (!reg || !service_name || !out_matches || max_matches == 0u) {
		return 0u;
	}
	for (uint32_t i = 0u; i < reg->count && i < PD_MAPPER_MAX_DOMAINS; i++) {
		if (cell_streq_n(reg->entries[i].service_name, service_name, PD_MAPPER_STR_MAX)) {
			if (found < max_matches) {
				out_matches[found] = &reg->entries[i];
			}
			found++;
		}
	}
	return (found < max_matches) ? found : max_matches;
}

int pd_mapper_handle_qmi(const struct pd_mapper_registry *reg,
			 const uint8_t *req, uint32_t req_len,
			 uint8_t *resp, uint32_t resp_cap, uint32_t *resp_len)
{
	struct cell_qmi_hdr h;
	struct cell_qmi_reader rd;
	struct cell_qmi_writer w;
	int rc;

	if (!reg || !req || !resp || !resp_len) {
		return CELL_EINVAL;
	}
	rc = cell_qmi_decode_hdr(req, req_len, &h, &rd);
	if (rc != CELL_OK) {
		return rc;
	}
	if (h.type != QMI_TYPE_REQUEST) {
		return CELL_EPROTO;
	}

	cell_qmi_writer_init(&w, resp, resp_cap, QMI_TYPE_RESPONSE, h.txn_id, h.msg_id);

	switch (h.msg_id) {
	case QMI_SERVREG_LOC_GET_DOMAINS_REQ: {
		struct cell_qmi_tlv t_name;
		char name[PD_MAPPER_STR_MAX];
		const struct pd_domain_entry *matches[PD_MAPPER_MAX_DOMAINS];
		uint32_t nmatch;
		uint8_t list_buf[512];
		uint32_t pos = 0u;

		if (cell_qmi_find_tlv(req, req_len, 0x01u, &t_name) != CELL_OK ||
		    t_name.len == 0u || t_name.len >= PD_MAPPER_STR_MAX) {
			cell_qmi_writer_result(&w, QMI_RESULT_FAILURE, QMI_ERR_MISSING_ARG);
			break;
		}
		cell_memcpy(name, t_name.val, t_name.len);
		name[t_name.len] = '\0';

		nmatch = pd_mapper_lookup(reg, name, matches, PD_MAPPER_MAX_DOMAINS);
		if (nmatch == 0u) {
			cell_qmi_writer_result(&w, QMI_RESULT_FAILURE, QMI_ERR_INVALID_ARG);
			break;
		}

		/* Pack list TLV 0x12: count(1B) + {name_len(1B), name[], inst(4B LE), sd_valid(1B), sd(4B LE)} */
		list_buf[pos++] = (uint8_t)nmatch;
		for (uint32_t i = 0u; i < nmatch; i++) {
			uint32_t dlen = (uint32_t)cell_strnlen(matches[i]->domain_path, PD_MAPPER_STR_MAX - 1u);
			if (pos + 1u + dlen + 9u > sizeof(list_buf)) {
				cell_qmi_writer_result(&w, QMI_RESULT_FAILURE, QMI_ERR_NO_MEMORY);
				return cell_qmi_writer_finish(&w, resp_len);
			}
			list_buf[pos++] = (uint8_t)dlen;
			cell_memcpy(list_buf + pos, matches[i]->domain_path, dlen);
			pos += dlen;
			cell_wr_le32(list_buf + pos, matches[i]->instance_id);
			pos += 4u;
			list_buf[pos++] = matches[i]->service_data_valid;
			cell_wr_le32(list_buf + pos, matches[i]->service_data);
			pos += 4u;
		}
		cell_qmi_writer_result(&w, QMI_RESULT_SUCCESS, QMI_ERR_NONE);
		cell_qmi_writer_u16(&w, 0x10u, (uint16_t)nmatch); /* total_domains */
		cell_qmi_writer_u8(&w, 0x11u, 1u);                /* db_rev_count */
		cell_qmi_writer_tlv(&w, 0x12u, list_buf, (uint16_t)pos);
		break;
	}
	case QMI_SERVREG_LOC_REG_LISTENER_REQ:
	case QMI_SERVREG_LOC_PFR_REQ:
		cell_qmi_writer_result(&w, QMI_RESULT_SUCCESS, QMI_ERR_NONE);
		break;
	default:
		cell_qmi_writer_result(&w, QMI_RESULT_FAILURE, QMI_ERR_NOT_SUPPORTED);
		break;
	}
	return cell_qmi_writer_finish(&w, resp_len);
}

#include "rmtfs_ufs5_ro.inc"
#include "modem_fw_ro.inc"
