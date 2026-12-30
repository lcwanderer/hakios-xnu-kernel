// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Called once, immediately after the existing read-only firmware mount.
 * No mount, device I/O or writes from this test. The caller's normal log
 * sinks emit the result. Never include the probe contents in a log line. */
#ifdef KERNEL
#include <libkern/crypto/sha2.h>
#include <sys/vnode_internal.h>
#endif
#define VR_PATH UFS5_APFS_RW_MNT_DIR "/venice-offline-probe.txt"
#define VR_LENGTH 4129
#define VR_ALLOC (2u * UFS5_HW_PAGE_BYTES)

static bool
vr_pattern(const unsigned char *buf)
{
	for (unsigned i = 0; i < VR_LENGTH; ++i) {
		unsigned char ch = buf[i];
		if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f')) || ch != buf[i % 32u]) {
			return false;
		}
	}
	return true;
}

static void
vr_digest(const unsigned char *buf, char *hex)
{
	static const char digits[] = "0123456789abcdef";
	unsigned char digest[32];
	SHA256_CTX hash;
	SHA256_Init(&hash);
	SHA256_Update(&hash, buf, VR_LENGTH);
	SHA256_Final(digest, &hash);
	for (unsigned i = 0; i < sizeof(digest); ++i) {
		hex[i * 2] = digits[digest[i] >> 4];
		hex[i * 2 + 1] = digits[digest[i] & 15];
	}
	hex[64] = 0;
}

static void
venice_apfs_read_test(vfs_context_t ctx, int mount_rc)
{
	uint32_t arg = 0;
	if (!PE_parse_boot_argn("apfs_readtest", &arg, sizeof(arg)) || arg != 1u) {
		return;
	}
	char line[208], hex[65] = "-";
	vnode_t vp = NULLVP;
	unsigned char *buf = NULL;
	uint32_t crc = 0;
	int rc = mount_rc, close_rc = -1, bytes = 0, resid = VR_LENGTH;
	int ro = 0, eof = 0, pattern = 0;
	off_t length = -1;
	const char *stage = "mount";
	if (rc != 0) {
		goto report;
	}
	stage = "layout";
	if (!g_ufs5.ready || g_ufs5.quiesced || !g_ufs5.rw_valid ||
	    !ufs5_unixnu_layout(g_ufs5.disk, &g_ufs5.unixnu) ||
	    !g_ufs5.unixnu_rw.valid || g_ufs5.unixnu_rw.first_lba != VENICE_FW_FIRST ||
	    g_ufs5.unixnu_rw.num_blocks != UFS5_RW_NUM_BLOCKS ||
	    g_ufs5.unixnu_rw.last_lba != VENICE_FW_FIRST + UFS5_RW_NUM_BLOCKS - 1u) {
		rc = EINVAL;
		goto report;
	}
	stage = "open";
	rc = vnode_open(VR_PATH, FREAD | O_NOFOLLOW, 0, 0, &vp, ctx);
	if (rc != 0) {
		goto report;
	}
	stage = "type";
	ro = vnode_vfsisrdonly(vp) != 0;
	if (!ro || !vnode_isreg(vp)) {
		rc = EINVAL;
		goto done;
	}
	stage = "size";
	rc = vnode_size(vp, &length, ctx);
	if (rc || length != VR_LENGTH) {
		if (!rc) { rc = EINVAL; }
		goto done;
	}
	stage = "alloc";
	buf = IOMallocAligned(VR_ALLOC, UFS5_HW_PAGE_BYTES);
	if (!buf) {
		rc = ENOMEM;
		goto done;
	}
	stage = "read";
	rc = vn_rdwr(UIO_READ, vp, (caddr_t)buf, VR_LENGTH, 0, UIO_SYSSPACE, IO_NOCACHE,
	    vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
	if (resid >= 0 && resid <= VR_LENGTH) { bytes = VR_LENGTH - resid; }
	if (rc || bytes != VR_LENGTH) {
		if (!rc) { rc = EIO; }
		goto done;
	}
	stage = "eof";
	resid = 1;
	rc = vn_rdwr(UIO_READ, vp, (caddr_t)(buf + VR_LENGTH), 1, VR_LENGTH, UIO_SYSSPACE, IO_NOCACHE,
	    vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
	if (rc || resid != 1) {
		if (!rc) { rc = EIO; }
		goto done;
	}
	eof = 1;
	crc = ufs5_crc32_ieee(buf, VR_LENGTH);
	vr_digest(buf, hex);
	pattern = vr_pattern(buf);
	stage = pattern ? "close" : "format";
	if (!pattern) { rc = EINVAL; }
done:
	close_rc = vnode_close(vp, FREAD, ctx);
	if (!rc) { rc = close_rc; }
	if (!rc) { stage = "ok"; }
	if (buf) {
		bzero(buf, VR_ALLOC);
		IOFreeAligned(buf, VR_ALLOC);
	}
report:
	snprintf(line, sizeof(line),
	    "VENICE-APFS-READ: stage=%s rc=%d ro=%d size=%lld bytes=%d eof=%d pattern=%d close=%d crc32=%08x\n",
	    stage, rc, ro, (long long)length, bytes, eof, pattern, close_rc, crc);
	ufs5_log_fmt(line);
	if (eof) {
		snprintf(line, sizeof(line), "VENICE-APFS-READ: sha256=%s\n", hex);
		ufs5_log_fmt(line);
	}
}
