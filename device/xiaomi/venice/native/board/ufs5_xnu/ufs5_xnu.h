// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XNU kernel integration for strictly read-only SM8950 UFSHCI 5.0 + LUN-0
 * "unixnu" block/character device nodes (/dev/ufs_unixnu, /dev/rufs_unixnu).
 */
#ifndef HAKIOS_UFS5_XNU_H
#define HAKIOS_UFS5_XNU_H

#ifdef KERNEL

#include <mach/boolean.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Boot-arg driven bringup (intended call site: late bsd_init before vfs_mountroot):
 *   - ufs5_probe=1 : non-destructive MMIO + SMMU SID 0x60 probe log only.
 *   - ufs5_ro=1    : full strictly read-only switch-in, Slot-0 TUR proof, LUN-0
 *                    GPT verification, and /dev/[r]ufs_unixnu registration.
 * If neither boot-arg is set, does nothing (zero MMIO access).
 */
int ufs5_xnu_init(void);

/*
 * Quiesce controller before HyperOS return / reboot / shutdown.
 * Restores ABL's exact UTRLBA/UTRLBAU/UTRLRSR/IE and SMMU state (idempotent).
 */
int ufs5_xnu_quiesce(void);

boolean_t ufs5_xnu_is_ready(void);
dev_t ufs5_xnu_unixnu_dev(void);
const char *ufs5_xnu_unixnu_path(void);

#ifdef __cplusplus
}
#endif

#endif /* KERNEL */
#endif /* HAKIOS_UFS5_XNU_H */
