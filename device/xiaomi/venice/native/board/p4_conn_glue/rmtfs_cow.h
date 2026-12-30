/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * rmtfs_cow.h -- Strictly read-only EFS RMTFS (QMI 0x0e) server with 100% RAM
 * Copy-on-Write interception (postmarketOS / linux-msm `rmtfs -r` discipline)
 * plus SERVREG_LOC / pd-mapper (QMI 0x42) registry and `.jsn` entry parser.
 *
 * HARDWARE RED LINE:
 *   Physical UFS partitions (`modemst1`, `modemst2`, `fsg`, `fsc`) contain the
 *   device's unique IMEI and factory RF calibration. This module MUST NEVER
 *   write a single byte to physical backing storage. The backing store vtable
 *   deliberately contains NO write function pointer, and `rmtfs_flush_backing`
 *   unconditionally returns CELL_EROFS.
 */
#ifndef VENICE_RMTFS_COW_H
#define VENICE_RMTFS_COW_H

#include "qrtr_qmi_codec.h"
#include "venice_cellular_dt.h"

/* QMI RMTFS (0x0e) message IDs */
#define QMI_RMTFS_OPEN_REQ              0x0001u
#define QMI_RMTFS_CLOSE_REQ             0x0002u
#define QMI_RMTFS_RW_IOVEC_REQ          0x0003u
#define QMI_RMTFS_ALLOC_BUFF_REQ        0x0004u
#define QMI_RMTFS_GET_DEV_ERROR_REQ     0x0005u

/* QMI RMTFS TLVs */
#define RMTFS_TLV_PATH                  0x01u
#define RMTFS_TLV_CALLER_ID             0x01u
#define RMTFS_TLV_RW_CALLER_ID          0x01u
#define RMTFS_TLV_RW_DIRECTION          0x02u /* 0 = read, 1 = write */
#define RMTFS_TLV_RW_IOVEC              0x03u /* count(1) + {sector, nsec, phys_off}[] */
#define RMTFS_TLV_RW_FORCE_SYNC         0x10u
#define RMTFS_TLV_ALLOC_BUFF_ADDR       0x01u
#define RMTFS_TLV_ALLOC_BUFF_SIZE       0x01u
#define RMTFS_TLV_OPEN_CALLER_ID        0x10u
#define RMTFS_TLV_DEV_ERROR             0x10u

#define RMTFS_SECTOR_SIZE               512u
#define RMTFS_MAX_PARTITIONS            4u
#define RMTFS_MAX_IOVEC                 16u
#define RMTFS_MAX_COW_SECTORS           256u
#define RMTFS_PATH_MAX                  64u

/* Logical EFS partition IDs */
enum rmtfs_part_id {
	RMTFS_PART_FS1 = 0, /* /boot/modem_fs1  -> modemst1 (RO) */
	RMTFS_PART_FS2 = 1, /* /boot/modem_fs2  -> modemst2 (RO) */
	RMTFS_PART_FSG = 2, /* /boot/modem_fsg  -> fsg      (RO) */
	RMTFS_PART_FSC = 3  /* /boot/modem_fsc  -> fsc      (RO) */
};

/*
 * Read-only backing store callback. Deliberately has NO write pointer so
 * writing to physical UFS EFS partitions is structurally impossible.
 */
struct rmtfs_ro_backing {
	void *ctx;
	int (*read_sectors)(void *ctx, enum rmtfs_part_id part,
			    uint32_t sector, uint32_t count,
			    uint8_t *dst, uint32_t dst_cap);
	uint32_t sector_count[RMTFS_MAX_PARTITIONS];
};

struct rmtfs_cow_slot {
	bool     valid;
	uint8_t  part_id;
	uint32_t sector;
	uint8_t  data[RMTFS_SECTOR_SIZE];
};

struct rmtfs_open_handle {
	bool               open;
	enum rmtfs_part_id part;
	uint32_t           caller_id;
};

struct rmtfs_stats {
	uint64_t opens;
	uint64_t closes;
	uint64_t reads;
	uint64_t read_sectors;
	uint64_t cow_writes;
	uint64_t cow_write_sectors;
	uint64_t cow_read_hits;
	uint64_t cow_evict_rejects;
	uint64_t backing_write_ops;     /* HARD INVARIANT: ALWAYS 0 */
	uint64_t backing_write_refused;
	uint64_t bounds_rejected;
	uint64_t path_rejected;
	uint32_t dirty_sectors;
};

struct rmtfs_server {
	struct rmtfs_ro_backing  backing;
	uint8_t                 *carveout;
	uint32_t                 carveout_size;
	uint64_t                 carveout_pa;
	bool                     ram_cow_enabled; /* true = `rmtfs -r` RAM CoW; false = hard deny writes */
	struct rmtfs_open_handle handles[RMTFS_MAX_PARTITIONS];
	struct rmtfs_cow_slot    cow[RMTFS_MAX_COW_SECTORS];
	struct rmtfs_stats       stats;
	uint32_t                 next_caller_id;
};

int rmtfs_init(struct rmtfs_server *srv, const struct rmtfs_ro_backing *ro,
	       uint8_t *carveout, uint32_t carveout_size, uint64_t carveout_pa,
	       bool ram_cow_enabled);

/* Always returns CELL_EROFS. Exists to assert/audit the read-only red line. */
int rmtfs_flush_backing(struct rmtfs_server *srv);
int rmtfs_write_backing(struct rmtfs_server *srv, enum rmtfs_part_id part,
			uint32_t sector, uint32_t count, const uint8_t *src);
int rmtfs_erase_backing(struct rmtfs_server *srv, enum rmtfs_part_id part,
			uint32_t sector, uint32_t count);
int rmtfs_discard_backing(struct rmtfs_server *srv, enum rmtfs_part_id part,
			  uint32_t sector, uint32_t count);

/* Handle one incoming QMI RMTFS (0x0e) request and encode response. */
int rmtfs_handle_qmi(struct rmtfs_server *srv, const uint8_t *req, uint32_t req_len,
		     uint8_t *resp, uint32_t resp_cap, uint32_t *resp_len);

/* ---- QMI SERVREG_LOC / pd-mapper (service 0x42) ---- */
#define QMI_SERVREG_LOC_REG_LISTENER_REQ    0x0020u
#define QMI_SERVREG_LOC_GET_DOMAINS_REQ     0x0021u
#define QMI_SERVREG_LOC_PFR_REQ             0x0023u

#define PD_MAPPER_MAX_DOMAINS               9u
#define PD_MAPPER_STR_MAX                   64u

struct pd_domain_entry {
	char     service_name[PD_MAPPER_STR_MAX];
	char     domain_path[PD_MAPPER_STR_MAX];
	uint32_t instance_id;
	uint8_t  service_data_valid;
	uint32_t service_data;
};

struct pd_mapper_registry {
	uint32_t               count;
	struct pd_domain_entry entries[PD_MAPPER_MAX_DOMAINS];
};

/* Load default SM8950 (venice) MPSS + ADSP + CDSP protection domain table. */
void pd_mapper_init_venice_v4(struct pd_mapper_registry *reg);

/* Lightweight bounded parser for a single pd-mapper `.jsn` domain line/object. */
int pd_mapper_parse_json_entry(const char *json, uint32_t json_len,
			       struct pd_domain_entry *out);

/* Lookup domain entries matching `service_name`. */
uint32_t pd_mapper_lookup(const struct pd_mapper_registry *reg,
			  const char *service_name,
			  const struct pd_domain_entry **out_matches,
			  uint32_t max_matches);

/* Handle one incoming QMI SERVREG_LOC (0x42) request and encode response. */
int pd_mapper_handle_qmi(const struct pd_mapper_registry *reg,
			 const uint8_t *req, uint32_t req_len,
			 uint8_t *resp, uint32_t resp_cap, uint32_t *resp_len);

#include "rmtfs_ufs5_ro.h"
#include "modem_fw_ro.h"

#endif /* VENICE_RMTFS_COW_H */
