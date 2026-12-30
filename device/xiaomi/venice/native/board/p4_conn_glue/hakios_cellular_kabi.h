/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * hakios_cellular_kabi.h -- Exact kernel-side C ABI mirror of:
 *   - platform/ios-24c69-cellular-xpc-v5/src/hakios_cellular.h
 *   - platform/ios-24c69-cellular-xpc-v5/src/hakios_ims_volte.h
 *
 * Shared between CW2-A (`drivers/xnu-venice-p4-conn-v6/`) and userspace
 * `HakiosCellular` v5 (`/dev/hakios_cellular` + `kern.hakios.cellular.*`).
 * Strictly pure-integer C11 ABI (zero FP/SIMD, zero heap ownership transfer).
 * Layout equality is checked with _Static_assert in host tests against the
 * original userspace headers.
 */
#ifndef HAKIOS_CELLULAR_KABI_H
#define HAKIOS_CELLULAR_KABI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HAKIOS_DATA_SERVICE_ID              "0000000100000001"
#define HAKIOS_CELL_DEV_PATH                "/dev/hakios_cellular"
#define HAKIOS_CELL_SYSCTL_SNAPSHOT         "kern.hakios.cellular.snapshot"
#define HAKIOS_CELL_SYSCTL_IMS_PDN          "kern.hakios.cellular.ims_pdn"
#define HAKIOS_CELL_SYSCTL_DATA_ENABLED     "kern.hakios.cellular.data_enabled"
#define HAKIOS_CELL_SYSCTL_AIRPLANE_MODE    "kern.hakios.cellular.airplane_mode"

/* Versioned kernel ABI magic/version */
#define HKCELL_KABI_MAGIC                   0x4c454348u /* 'HCEL' */
#define HKCELL_KABI_VERSION                 1u

/* Portable _IOR/_IOW encoding (matches Darwin <sys/ioccom.h> & hakios_cellular.h) */
#define HKCELL_IOCPARM_MASK                 0x1fffu
#define HKCELL_IOC_OUT                      0x40000000u
#define HKCELL_IOC_IN                       0x80000000u
#define HKCELL_IOC(inout, group, num, len) \
	((unsigned long)((inout) | ((((unsigned long)(len)) & HKCELL_IOCPARM_MASK) << 16) | \
	(((unsigned long)(group)) << 8) | ((unsigned long)(num))))
#define HKCELL_IOR_SNAPSHOT   HKCELL_IOC(HKCELL_IOC_OUT, 'H', 1u, sizeof(struct hkcell_kioctl_snapshot))
#define HKCELL_IOW_CTRL       HKCELL_IOC(HKCELL_IOC_IN,  'H', 2u, sizeof(struct hkcell_kioctl_ctrl))
#define HKCELL_IOR_IMS_PDN    HKCELL_IOC(HKCELL_IOC_OUT, 'H', 3u, sizeof(struct hkcell_kioctl_ims_pdn))
#define HKCELL_IOW_VOLTE      HKCELL_IOC(HKCELL_IOC_IN,  'H', 4u, sizeof(struct hkcell_kioctl_volte))

/* Control commands for HKCELL_IOW_CTRL */
#define HKCELL_CTRL_SET_DATA_ENABLED        1u
#define HKCELL_CTRL_SET_AIRPLANE_MODE       2u

/* Negative errno constants (aligned with hakios_cellular.h & CELL_*) */
#define HKCELL_ERR_ENOENT                   (-2)
#define HKCELL_ERR_ENODEV                   (-19)
#define HKCELL_ERR_EINVAL                   (-22)
#define HKCELL_ERR_ENOSPC                   (-28)
#define HKCELL_ERR_EROFS                    (-30)
#define HKCELL_ERR_EPROTO                   (-71)
#define HKCELL_ERR_EBADMSG                  (-74)
#define HKCELL_ERR_EOPNOTSUPP               (-95)

#define HAKIOS_RMTFS_EROFS                  (-30)

/* IMS VoLTE / VoNR constants (matching hakios_ims_volte.h) */
#define HKIMS_DEFAULT_MUX_ID                2u
#define HKIMS_DEFAULT_IFNAME                "pdp_ip1"
#define HKIMS_DEFAULT_SIP_PORT              5060u
#define HKIMS_DEFAULT_RTP_PORT              49152u
#define HKIMS_DEFAULT_EXPIRES_SEC           3600u

enum hkcell_rat_tech {
	HKCELL_RAT_TECH_NONE = 0,
	HKCELL_RAT_TECH_LTE,
	HKCELL_RAT_TECH_NR_NSA,
	HKCELL_RAT_TECH_NR_SA
};

enum hkcell_voice_policy {
	HKCELL_VOICE_NONE = 0,
	HKCELL_VOICE_VOLTE_IMSD = 1,
	HKCELL_VOICE_CS_2G3G = 2 /* REJECTED: retired 2G/3G CS */
};

/* Binary ABI structs (exact field order & types matching hakios_cellular.h) */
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
	uint8_t  rmtfs_ro_ufs;           /* HARD INVARIANT: always 1 */
	int32_t  rmtfs_flush_rc;         /* HARD INVARIANT: always -30 (-EROFS) */
	uint8_t  rat_tech;               /* enum hkcell_rat_tech */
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
	uint32_t voice_mode;             /* enum hkcell_voice_policy (CS_2G3G -> -95) */
	uint32_t adsp_voice_stream_id;
};

/* Kernel bridge provider vtable (must match p4-ipa-v9/src/hakios_cell_kabi.h). */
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

#ifdef __cplusplus
}
#endif

#endif /* HAKIOS_CELLULAR_KABI_H */
