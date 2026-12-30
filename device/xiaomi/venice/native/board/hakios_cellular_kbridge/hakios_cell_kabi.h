/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * hakios_cell_kabi.h -- Freestanding kernel ABI mirror matching
 * platform/ios-24c69-cellular-xpc-v5/src/hakios_cellular.h and
 * platform/ios-24c69-cellular-xpc-v5/src/hakios_ims_volte.h byte-for-byte.
 *
 * Provides:
 *   - /dev/hakios_cellular ioctl structs, magic/version, and encodings.
 *   - kern.hakios.cellular.{snapshot,ims_pdn,data_enabled,airplane_mode} names.
 *   - Fail-closed kernel bridge vtable + lifecycle API (host & XNU testable).
 *
 * Hard safety invariants:
 *   - rmtfs_ro_ufs == 1 and rmtfs_flush_rc == -30 (-EROFS) ALWAYS enforced.
 *   - Retired 2G/3G CS voice (HKCELL_VOICE_CS_2G3G) ALWAYS rejected (-95).
 *   - ZERO fake SIM / fake signal / fake carrier / fake IMS spoofing.
 */
#ifndef HAKIOS_CELL_KABI_H
#define HAKIOS_CELL_KABI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HKCELL_DEV_NAME                     "hakios_cellular"
#define HKCELL_DEV_PATH                     "/dev/hakios_cellular"
#define HKCELL_WIRELESS_GID                 25u /* iOS 24C69 _wireless group */
#define HKCELL_SYSCTL_SNAPSHOT              "kern.hakios.cellular.snapshot"
#define HKCELL_SYSCTL_IMS_PDN               "kern.hakios.cellular.ims_pdn"
#define HKCELL_SYSCTL_DATA_ENABLED          "kern.hakios.cellular.data_enabled"
#define HKCELL_SYSCTL_AIRPLANE_MODE         "kern.hakios.cellular.airplane_mode"

#define HKCELL_KABI_MAGIC                   0x4c454348u /* 'HCEL' */
#define HKCELL_KABI_VERSION                 1u

#define HKCELL_IOCPARM_MASK                 0x1fffu
#define HKCELL_IOC_OUT                      0x40000000u
#define HKCELL_IOC_IN                       0x80000000u
#define HKCELL_IOC(inout, group, num, len) \
	((unsigned long)((inout) | ((((unsigned long)(len)) & HKCELL_IOCPARM_MASK) << 16) | \
	(((unsigned long)(group)) << 8) | ((unsigned long)(num))))

/* Negative errno contract (matches hakios_cellular.h & p4-conn-v5) */
#define HKCELL_ERR_ENOENT                   (-2)
#define HKCELL_ERR_ENODEV                   (-19)
#define HKCELL_ERR_EINVAL                   (-22)
#define HKCELL_ERR_ENOSPC                   (-28)
#define HKCELL_ERR_EROFS                    (-30)
#define HKCELL_ERR_EPROTO                   (-71)
#define HKCELL_ERR_EBADMSG                  (-74)
#define HKCELL_ERR_EOPNOTSUPP               (-95)
#define HAKIOS_RMTFS_EROFS                  (-30)

#define HKCELL_CTRL_CMD_DATA_ENABLED        1u
#define HKCELL_CTRL_CMD_AIRPLANE_MODE       2u

#define HKCELL_DEFAULT_DATA_MUX_ID          1u
#define HKCELL_DEFAULT_IMS_MUX_ID           2u
#define HKCELL_DEFAULT_PDP_IFNAME           "pdp_ip0"
#define HKCELL_DEFAULT_IMS_IFNAME           "pdp_ip1"

enum hkcell_kabi_rat_tech {
	HKCELL_KABI_RAT_NONE   = 0,
	HKCELL_KABI_RAT_LTE    = 1,
	HKCELL_KABI_RAT_NR_NSA = 2,
	HKCELL_KABI_RAT_NR_SA  = 3
};

enum hkcell_kabi_voice_policy {
	HKCELL_KABI_VOICE_NONE       = 0,
	HKCELL_KABI_VOICE_VOLTE_IMSD = 1,
	HKCELL_KABI_VOICE_CS_2G3G    = 2 /* REJECTED: -95 (-EOPNOTSUPP) */
};

/* Binary ABI structs -- MUST stay byte-for-byte identical to hakios_cellular.h */
struct hkcell_kioctl_snapshot {
	uint32_t magic;                  /* HKCELL_KABI_MAGIC */
	uint16_t version;                /* HKCELL_KABI_VERSION */
	uint16_t size;                   /* sizeof(struct hkcell_kioctl_snapshot) */
	uint8_t  sim_present;
	uint8_t  pin_locked;
	uint8_t  airplane_mode;
	uint8_t  cellular_data_enabled;
	uint8_t  registered;
	uint8_t  roaming;
	uint8_t  pdp_up;
	uint8_t  rmtfs_ro_ufs;           /* immutable: 1 */
	int32_t  rmtfs_flush_rc;         /* immutable: -30 */
	uint8_t  rat_tech;               /* enum hkcell_kabi_rat_tech */
	uint8_t  signal_bars;            /* 0..4 */
	int16_t  rsrp_dbm;               /* [-150..-30] or -140 when unknown */
	int16_t  rsrq_db;
	int16_t  snr_tenth_db;
	uint16_t mcc;
	uint16_t mnc;
	uint32_t tac;
	uint64_t cell_id;
	uint8_t  data_mux_id;            /* default 1 */
	uint8_t  mnc_digits;             /* 0=auto, 2=2-digit, 3=3-digit MNC */
	uint8_t  reserved[2];
	char     carrier_name[32];
	char     iso_country_code[4];
	char     iccid[24];
	char     imsi[20];
	char     pdp_ifname[16];         /* "pdp_ip0" */
};

struct hkcell_kioctl_ctrl {
	uint32_t magic;
	uint16_t version;
	uint16_t size;
	uint32_t cmd;                    /* 1 = set_data_enabled, 2 = set_airplane_mode */
	uint32_t value;                  /* 0 or 1 */
};

struct hkcell_kioctl_ims_pdn {
	uint32_t magic;
	uint16_t version;
	uint16_t size;
	uint8_t  ims_pdp_up;
	uint8_t  ims_mux_id;             /* must be != 0 and != data_mux_id */
	uint8_t  local_is_v6;
	uint8_t  has_pcscf_v4;
	uint8_t  has_pcscf_v6;
	uint8_t  reserved[3];
	uint16_t local_port;
	uint16_t pcscf_port;
	uint32_t pcscf_v4;
	uint8_t  pcscf_v6[16];
	uint8_t  local_ip[16];
	char     ims_ifname[16];         /* "pdp_ip1" */
};

struct hkcell_kioctl_volte {
	uint32_t magic;
	uint16_t version;
	uint16_t size;
	uint32_t voice_mode;             /* enum hkcell_kabi_voice_policy */
	uint32_t adsp_voice_stream_id;
};

#define HKCELL_IOR_SNAPSHOT   HKCELL_IOC(HKCELL_IOC_OUT, 'H', 1u, sizeof(struct hkcell_kioctl_snapshot))
#define HKCELL_IOW_CTRL       HKCELL_IOC(HKCELL_IOC_IN,  'H', 2u, sizeof(struct hkcell_kioctl_ctrl))
#define HKCELL_IOR_IMS_PDN    HKCELL_IOC(HKCELL_IOC_OUT, 'H', 3u, sizeof(struct hkcell_kioctl_ims_pdn))
#define HKCELL_IOW_VOLTE      HKCELL_IOC(HKCELL_IOC_IN,  'H', 4u, sizeof(struct hkcell_kioctl_volte))

/* Exact ABI size, field-offset, and ioctl encoding assertions */
_Static_assert(sizeof(struct hkcell_kioctl_snapshot) == 152u, "snapshot size must be 152");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, magic) == 0u, "magic off");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, version) == 4u, "version off");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, size) == 6u, "size off");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, sim_present) == 8u, "sim_present off");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, rmtfs_ro_ufs) == 15u, "rmtfs_ro_ufs off");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, rmtfs_flush_rc) == 16u, "rmtfs_flush_rc off");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, rat_tech) == 20u, "rat_tech off");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, signal_bars) == 21u, "signal_bars off");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, rsrp_dbm) == 22u, "rsrp_dbm off");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, rsrq_db) == 24u, "rsrq_db off");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, snr_tenth_db) == 26u, "snr_tenth_db off");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, mcc) == 28u, "mcc off");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, mnc) == 30u, "mnc off");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, tac) == 32u, "tac off");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, cell_id) == 40u, "cell_id off");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, data_mux_id) == 48u, "data_mux_id off");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, mnc_digits) == 49u, "mnc_digits off");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, carrier_name) == 52u, "carrier_name off");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, iso_country_code) == 84u, "iso off");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, iccid) == 88u, "iccid off");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, imsi) == 112u, "imsi off");
_Static_assert(offsetof(struct hkcell_kioctl_snapshot, pdp_ifname) == 132u, "pdp_ifname off");

_Static_assert(sizeof(struct hkcell_kioctl_ctrl) == 16u, "ctrl size must be 16");
_Static_assert(offsetof(struct hkcell_kioctl_ctrl, cmd) == 8u, "ctrl cmd off");
_Static_assert(offsetof(struct hkcell_kioctl_ctrl, value) == 12u, "ctrl value off");

_Static_assert(sizeof(struct hkcell_kioctl_ims_pdn) == 72u, "ims_pdn size must be 72");
_Static_assert(offsetof(struct hkcell_kioctl_ims_pdn, ims_pdp_up) == 8u, "ims_pdp_up off");
_Static_assert(offsetof(struct hkcell_kioctl_ims_pdn, ims_mux_id) == 9u, "ims_mux_id off");
_Static_assert(offsetof(struct hkcell_kioctl_ims_pdn, local_port) == 16u, "local_port off");
_Static_assert(offsetof(struct hkcell_kioctl_ims_pdn, pcscf_port) == 18u, "pcscf_port off");
_Static_assert(offsetof(struct hkcell_kioctl_ims_pdn, pcscf_v4) == 20u, "pcscf_v4 off");
_Static_assert(offsetof(struct hkcell_kioctl_ims_pdn, pcscf_v6) == 24u, "pcscf_v6 off");
_Static_assert(offsetof(struct hkcell_kioctl_ims_pdn, local_ip) == 40u, "local_ip off");
_Static_assert(offsetof(struct hkcell_kioctl_ims_pdn, ims_ifname) == 56u, "ims_ifname off");

_Static_assert(sizeof(struct hkcell_kioctl_volte) == 16u, "volte size must be 16");
_Static_assert(offsetof(struct hkcell_kioctl_volte, voice_mode) == 8u, "voice_mode off");
_Static_assert(offsetof(struct hkcell_kioctl_volte, adsp_voice_stream_id) == 12u, "stream_id off");

_Static_assert(HKCELL_IOR_SNAPSHOT == 0x40984801UL, "HKCELL_IOR_SNAPSHOT mismatch");
_Static_assert(HKCELL_IOW_CTRL     == 0x80104802UL, "HKCELL_IOW_CTRL mismatch");
_Static_assert(HKCELL_IOR_IMS_PDN  == 0x40484803UL, "HKCELL_IOR_IMS_PDN mismatch");
_Static_assert(HKCELL_IOW_VOLTE    == 0x80104804UL, "HKCELL_IOW_VOLTE mismatch");

/* Live hardware provider vtable (supplied by p4-ipa-v6 / p4-conn-v6 when active).
 * NULL callbacks always fail closed with HKCELL_ERR_ENODEV (-19). */
struct hkcell_kbridge_provider {
	uint32_t abi_magic;              /* HKCELL_KABI_MAGIC */
	uint16_t abi_version;            /* HKCELL_KABI_VERSION */
	uint16_t struct_size;            /* sizeof(struct hkcell_kbridge_provider) */
	void    *ctx;
	int (*read_snapshot)(void *ctx, struct hkcell_kioctl_snapshot *out);
	int (*read_ims_pdn)(void *ctx, struct hkcell_kioctl_ims_pdn *out);
	int (*set_data_enabled)(void *ctx, bool enabled);
	int (*set_airplane_mode)(void *ctx, bool enabled);
	int (*set_volte_mode)(void *ctx, uint32_t voice_mode, uint32_t stream_id);
	bool (*is_mpss_ready)(void *ctx);
};

struct hkcell_kbridge_stats {
	uint64_t ioctl_snapshot_ok;
	uint64_t ioctl_snapshot_unavail;
	uint64_t ioctl_ctrl_ok;
	uint64_t ioctl_ctrl_err;
	uint64_t ioctl_ims_ok;
	uint64_t ioctl_ims_unavail;
	uint64_t ioctl_volte_ok;
	uint64_t cs_fallback_rejected;
	uint64_t sysctl_reads;
	uint64_t sysctl_writes;
	uint64_t dev_opens;
	uint64_t dev_closes;
};

struct hkcell_kbridge_state {
	bool                            initialized;
	bool                            dev_registered;
	bool                            sysctls_registered;
	bool                            live_provider_bound;
	bool                            data_enabled;
	bool                            airplane_mode;
	uint32_t                        voice_mode;
	uint32_t                        adsp_voice_stream_id;
	uint32_t                        boot_cellular;
	uint32_t                        open_count;
	bool                            has_cached_snapshot;
	bool                            has_cached_ims;
	struct hkcell_kioctl_snapshot   cached_snapshot;
	struct hkcell_kioctl_ims_pdn    cached_ims;
	struct hkcell_kbridge_provider  provider;
	struct hkcell_kbridge_stats     stats;
};

/* Core pure-C bridge API (host & kernel) */
void hakios_cell_kbridge_init(struct hkcell_kbridge_state *st, uint32_t boot_cellular);
int  hakios_cell_kbridge_set_provider(struct hkcell_kbridge_state *st,
				      const struct hkcell_kbridge_provider *prov);
void hakios_cell_kbridge_clear_provider(struct hkcell_kbridge_state *st);
int  hakios_cell_kbridge_publish_snapshot(struct hkcell_kbridge_state *st,
					  const struct hkcell_kioctl_snapshot *snap);
int  hakios_cell_kbridge_publish_ims_pdn(struct hkcell_kbridge_state *st,
					 const struct hkcell_kioctl_ims_pdn *ims);
void hakios_cell_kbridge_clear_telemetry(struct hkcell_kbridge_state *st);
int  hakios_cell_kbridge_ioctl(struct hkcell_kbridge_state *st,
			       unsigned long cmd, void *data);
int  hakios_cell_kbridge_read_snapshot(struct hkcell_kbridge_state *st,
				       struct hkcell_kioctl_snapshot *out);
int  hakios_cell_kbridge_read_ims_pdn(struct hkcell_kbridge_state *st,
				      struct hkcell_kioctl_ims_pdn *out);
int  hakios_cell_kbridge_set_data_enabled(struct hkcell_kbridge_state *st, bool enabled);
int  hakios_cell_kbridge_set_airplane_mode(struct hkcell_kbridge_state *st, bool enabled);
int  hakios_cell_kbridge_set_volte_mode(struct hkcell_kbridge_state *st,
					uint32_t voice_mode, uint32_t stream_id);

/* Pure-C sysctl parent mutability planner (prevents writing into immutable
 * __DATA_CONST _sysctl__kern_hakios_children which lacks OID_MUTABLE_ANCHOR). */
enum hkcell_sysctl_plan {
	HKCELL_SYSCTL_PLAN_SKIP                   = 0,
	HKCELL_SYSCTL_PLAN_CREATE_HAKIOS_AND_CELL = 1,
	HKCELL_SYSCTL_PLAN_REUSE_MUTABLE_HAKIOS   = 2,
	HKCELL_SYSCTL_PLAN_FLAT_KERN_NODE         = 3,
};

enum hkcell_sysctl_plan hakios_cell_kbridge_plan_sysctl(
	bool kern_mutable, bool hakios_exists, bool hakios_mutable,
	bool cell_exists, bool cell_mutable, bool flat_exists, bool flat_mutable);

/* Singleton kernel lifecycle API (inert when cellular=0; fail-closed on cellular=1) */
int  hakios_cellular_kbridge_start(uint32_t boot_cellular);
void hakios_cellular_kbridge_stop(void);
int  hakios_cellular_kbridge_bind_provider(const struct hkcell_kbridge_provider *prov);
void hakios_cellular_kbridge_unbind_provider(void);
int  hakios_cellular_kbridge_update_snapshot(const struct hkcell_kioctl_snapshot *snap);
int  hakios_cellular_kbridge_update_ims_pdn(const struct hkcell_kioctl_ims_pdn *ims);
void hakios_cellular_kbridge_invalidate_telemetry(void);
void hakios_cellular_kbridge_get_stats(struct hkcell_kbridge_stats *out);

#ifdef __cplusplus
}
#endif

#endif /* HAKIOS_CELL_KABI_H */
