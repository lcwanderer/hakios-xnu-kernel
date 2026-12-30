// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Verify live Data volume identity on the APFS container object map. */
#include "identity.h"
int
venice_data_volume_id(struct apfs_nx *nx, uint64_t xid)
{
	if (!nx || xid < 2 || xid == UINT64_MAX || nx->xid != xid ||
	    nx->block_size != VDR_BS || nx->block_count != VDR_BLOCKS ||
	    nx->xp_desc_base != 1 || nx->xp_desc_blocks != VDR_DESC ||
	    nx->xp_data_base != VDR_DATA_FIRST || nx->xp_data_blocks != VDR_DATA ||
	    nx->fs_count != 1 || !nx->fs_oid[0] || memcmp(nx->uuid, VDR_NX_BYTES, 16))
		return EXDEV;
	const uint8_t *block;
	uint64_t addr;
	int rc = omap_find(&nx->omap, nx->fs_oid[0], xid, &addr);
	if (rc) return rc;
	if (addr < VDR_DATA_FIRST + VDR_DATA || addr >= VDR_BLOCKS) return EXDEV;
	rc = nx_block(nx, addr, &block, true);
	if (rc) return rc;
	const struct apfs_superblock *sb = (const struct apfs_superblock *)(const void *)block;
	uint64_t vxid = obj_xid(block);
	if (obj_type(block) != APFS_OBJECT_TYPE_FS || vxid < 2 || vxid > xid ||
	    le64(block + 8) != nx->fs_oid[0] || le32(block + 32) != APFS_MAGIC_VOL ||
	    sb->apfs_fs_index != 0 || sb->apfs_role != APFS_VOL_ROLE_DATA ||
	    memcmp(sb->apfs_volname, "Data", 5) || memcmp(sb->apfs_vol_uuid, VDR_VOLUME_BYTES, 16) ||
	    sb->apfs_fs_flags != APFS_FS_UNENCRYPTED ||
	    (sb->apfs_incompatible_features & APFS_INCOMPAT_SEALED_VOLUME))
		return EXDEV;
	return 0;
}
