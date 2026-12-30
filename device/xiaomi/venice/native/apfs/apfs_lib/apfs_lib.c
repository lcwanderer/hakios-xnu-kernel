/* SPDX-License-Identifier: APSL-2.0 */
#include <miscfs/apfs/apfs_lib.c>
#include "volume_id.inc"

/*
 * Read the volume's own apfs_vol_uuid (offset 0xf0 in struct apfs_superblock)
 * without changing struct apfs_vol or struct apfs_mount ABI layout.
 */
int apfs_vol_uuid_get(struct apfs_vol *vol, uint8_t out_uuid[16]);

int
apfs_vol_uuid_get(struct apfs_vol *vol, uint8_t out_uuid[16])
{
	const uint8_t *blk;
	uint64_t addr;
	int error;

	if (vol == NULL || vol->nx == NULL || out_uuid == NULL) {
		return EINVAL;
	}
	error = omap_find(&vol->nx->omap, vol->oid, vol->nx->xid, &addr);
	if (error != 0) {
		return error;
	}
	error = nx_block(vol->nx, addr, &blk, true);
	if (error != 0) {
		return error;
	}
	if (obj_type(blk) != APFS_OBJECT_TYPE_FS || le32(blk + 32) != APFS_MAGIC_VOL) {
		return EIO;
	}
	memcpy(out_uuid, blk + offsetof(struct apfs_superblock, apfs_vol_uuid), 16);
	return 0;
}
