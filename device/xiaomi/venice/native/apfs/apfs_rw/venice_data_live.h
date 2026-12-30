// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef VENICE_DATA_LIVE_H
#define VENICE_DATA_LIVE_H
#include <sys/types.h>
#include <stdint.h>

#define VENICE_DATA_LIVE_DEVNAME "ufs_unixnu_data"
#define VENICE_DATA_LIVE_PATH    "/dev/ufs_unixnu_data"

/* Returns the verified /dev/ufs_unixnu_data block dev_t while armed, else NODEV. */
dev_t ufs5_data_verified_dev(void);
/* Returns the verified live XID observed at boot (or 0 if unverified). */
uint64_t ufs5_data_verified_xid(void);
/* Flushes remaining dirty Data buckets and revokes ufs5_hc Data write grant. */
int ufs5_data_quiesce(void);
#endif
