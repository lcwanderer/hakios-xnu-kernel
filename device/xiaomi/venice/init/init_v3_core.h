// SPDX-License-Identifier: BSD-2-Clause-Patent
// Freestanding core parsing and formatting primitives for init-v3.
// Shared verbatim between arm64e PID 1 (init_v3.c) and host unit tests.
#ifndef INIT_V3_CORE_H
#define INIT_V3_CORE_H

#ifdef IV3_NOSTDINC
typedef __SIZE_TYPE__    size_t;
typedef __UINT8_TYPE__   uint8_t;
typedef __UINT16_TYPE__  uint16_t;
typedef __UINT32_TYPE__  uint32_t;
typedef __UINT64_TYPE__  uint64_t;
typedef __INT32_TYPE__   int32_t;
typedef __INT64_TYPE__   int64_t;
#ifndef NULL
#define NULL ((void *)0)
#endif
#else
#include <stddef.h>
#include <stdint.h>
#endif

#define IV3_MAX_BOOTARGS      1024u
#define IV3_MAX_DEVNAME       96u
#define IV3_MAX_PATH          384u
#define IV3_MAX_SYNTH_SPEC    768u
#define IV3_MAX_VNODES        32768u
#define IV3_EPOCH_MIN         1600000000L
#define IV3_EPOCH_2100        4102444800L
/* 2026-11-18 00:00:00 UTC (matches upstream drivers/iokit/build_date.h). */
#define IV3_BUILD_DATE_FLOOR  1794960000L

#define IV3_DEFAULT_ROOT_NAME   "ufs_unixnu_os"
#define IV3_DEFAULT_ROOT_DEV    "/dev/ufs_unixnu_os"
#define IV3_LAUNCHD_DARWIN_PATH "/sbin/launchd.darwin"
#define IV3_LAUNCHD_PATH        "/sbin/launchd"

#define IV3_DATA_APFS_DEV       "/dev/ufs_unixnu_data"
#define IV3_L10N_SENTINEL_PATH  "/private/var/db/.hakios_l10n_zh_v1"
#define IV3_TZ_LOCALTIME_PATH   "/private/var/db/timezone/localtime"
#define IV3_TZ_SHANGHAI_TARGET  "/usr/share/zoneinfo/Asia/Shanghai"

int iv3_should_seed_entry(long lstat_rc);
int iv3_should_apply_l10n(long sentinel_lstat_rc);
int iv3_is_l10n_seed_path(const char *path);

const char *iv3_select_launchd_path(long stat_darwin_rc);

struct iv3_boot_config {
	char     root_dev[IV3_MAX_DEVNAME];
	uint32_t init_stop;      /* 0 = full boot to launchd; 1..12 = stop after milestone N */
	uint32_t init_stop_halt; /* 1 = invoke reboot(RB_HALT) after emitting stop milestone */
	int64_t  epoch;          /* 0 if unset/invalid, else validated (IV3_EPOCH_MIN, IV3_EPOCH_2100) */
	uint8_t  has_rd_md0;     /* 1 if exact token "rd=md0" found in boot-args */
	uint8_t  root_overridden;
	uint8_t  var_apfs;       /* 1 if exact token "var_apfs=1" found in boot-args */
	uint8_t  pad[5];
};

enum iv3_skel_kind {
	IV3_SKEL_SKIP = 0,
	IV3_SKEL_DIR  = 1,
	IV3_SKEL_LINK = 2,
	IV3_SKEL_FILE = 3,
	IV3_SKEL_BAD  = -1,
};

struct iv3_skel_entry {
	enum iv3_skel_kind kind;
	uint32_t           mode; /* octal mode for DIR / FILE */
	uint32_t           uid;  /* decimal uid for DIR / FILE */
	uint32_t           gid;  /* decimal gid for DIR / FILE */
	char               path[IV3_MAX_PATH];   /* dst path (DIR / LINK / FILE) */
	char               source[IV3_MAX_PATH]; /* target (LINK) or relative image path (FILE) */
};

size_t iv3_strlen(const char *s);
int    iv3_strcmp(const char *a, const char *b);
int    iv3_strncmp(const char *a, const char *b, size_t n);
void  *iv3_memcpy(void *dst, const void *src, size_t n);
void  *iv3_memset(void *dst, int c, size_t n);

int    iv3_build_root_dev(const char *raw_arg, char *out, size_t cap);
int    iv3_build_container_spec(const char *root_dev, uint32_t container_idx, char *out, size_t cap);
int    iv3_build_synth_alias(const char *app_name, size_t name_len, char *out, size_t cap);

void   iv3_parse_bootargs(const char *bootargs, struct iv3_boot_config *cfg);
int    iv3_parse_skel_line(const char *line, size_t len, struct iv3_skel_entry *out);

uint32_t iv3_compute_maxvnodes(uint64_t memsize);
int64_t  iv3_build_date_seconds(const char *version);
int64_t  iv3_build_date_floor(const char *version);

/* Minimal stack-safe formatting helpers (no libc / no varargs). */
char *iv3_append_str(char *p, char *end, const char *s);
char *iv3_append_u64(char *p, char *end, uint64_t val);
char *iv3_append_i64(char *p, char *end, int64_t val);

#endif /* INIT_V3_CORE_H */
