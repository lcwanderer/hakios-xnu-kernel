// SPDX-License-Identifier: BSD-2-Clause-Patent
// Freestanding arm64e PID 1 bootstrap for Venice. Use the stock launchd path and no injection configuration.
// Zero libc, zero dylibs, zero heap allocation, raw Darwin arm64e syscalls.
#include "init_v3_core.h"

typedef unsigned long word;
extern long venice_bsd6(long number, word a0, word a1, word a2, word a3, word a4, word a5);

enum {
	IV3_SYS_EXIT               = 1,
	IV3_SYS_READ               = 3,
	IV3_SYS_WRITE              = 4,
	IV3_SYS_OPEN               = 5,
	IV3_SYS_CLOSE              = 6,
	IV3_SYS_UNLINK             = 10,
	IV3_SYS_CHDIR              = 12,
	IV3_SYS_CHMOD              = 15,
	IV3_SYS_CHOWN              = 16,
	IV3_SYS_GETPID             = 20,
	IV3_SYS_REBOOT             = 55,
	IV3_SYS_SYMLINK            = 57,
	IV3_SYS_EXECVE             = 59,
	IV3_SYS_DUP2               = 90,
	IV3_SYS_SELECT             = 93,
	IV3_SYS_FSYNC              = 95,
	IV3_SYS_GETTIMEOFDAY       = 116,
	IV3_SYS_SETTIMEOFDAY       = 122,
	IV3_SYS_MKDIR              = 136,
	IV3_SYS_MOUNT              = 167,
	IV3_SYS_SYSCTL             = 202,
	IV3_SYS_POLL               = 230,
	IV3_SYS_SYSCTLBYNAME       = 274,
	IV3_SYS_STAT64             = 338,
	IV3_SYS_LSTAT64            = 340,
	IV3_SYS_GETDIRENTRIES64    = 344,
	IV3_SYS_SIGSUSPEND_NOCANCEL = 410,
};

enum {
	IV3_EINTR       = 4,
	IV3_EEXIST      = 17,
	IV3_O_RDONLY    = 0,
	IV3_O_WRONLY    = 1,
	IV3_O_RDWR      = 2,
	IV3_O_CREAT     = 0x200,
	IV3_O_TRUNC     = 0x400,
	IV3_O_DIRECTORY = 0x100000,
	IV3_MNT_RDONLY  = 1,
	IV3_RB_HALT     = 0x08,
	IV3_WAIT_SECS   = 5,
	IV3_MAX_RETRY   = 3,
};

struct iv3_timeval {
	int64_t tv_sec;
	int32_t tv_usec;
	int32_t pad;
};

struct iv3_timespec {
	int64_t tv_sec;
	int64_t tv_nsec;
};

struct iv3_stat64 {
	int32_t             st_dev;
	uint16_t            st_mode;
	uint16_t            st_nlink;
	uint64_t            st_ino;
	uint32_t            st_uid;
	uint32_t            st_gid;
	int32_t             st_rdev;
	struct iv3_timespec st_atimespec;
	struct iv3_timespec st_mtimespec;
	struct iv3_timespec st_ctimespec;
	struct iv3_timespec st_birthtimespec;
	int64_t             st_size;
	int64_t             st_blocks;
	int32_t             st_blksize;
	uint32_t            st_flags;
	uint32_t            st_gen;
	int32_t             st_lspare;
	int64_t             st_qspare[2];
};

struct iv3_dirent64 {
	uint64_t d_ino;
	uint64_t d_seekoff;
	uint16_t d_reclen;
	uint16_t d_namlen;
	uint8_t  d_type;
	char     d_name[1024];
};

/* Zero-filled BSS scratch buffers (zero relocations, zero stack bloat). */
static char g_skel_buf[16384];
static char g_dirent_buf[8192];
static unsigned char g_copy_buf[4096];

static long
sys_read(long fd, void *buf, size_t len)
{
	return venice_bsd6(IV3_SYS_READ, (word)fd, (word)buf, (word)len, 0, 0, 0);
}

static long
sys_write(long fd, const void *buf, size_t len)
{
	return venice_bsd6(IV3_SYS_WRITE, (word)fd, (word)buf, (word)len, 0, 0, 0);
}

static long
sys_open(const char *path, int flags, int mode)
{
	return venice_bsd6(IV3_SYS_OPEN, (word)path, (word)flags, (word)mode, 0, 0, 0);
}

static long
sys_close(long fd)
{
	return venice_bsd6(IV3_SYS_CLOSE, (word)fd, 0, 0, 0, 0, 0);
}

static long
sys_unlink(const char *path)
{
	return venice_bsd6(IV3_SYS_UNLINK, (word)path, 0, 0, 0, 0, 0);
}

static long
sys_fsync(long fd)
{
	return venice_bsd6(IV3_SYS_FSYNC, (word)fd, 0, 0, 0, 0, 0);
}

static long
sys_lstat64(const char *path, struct iv3_stat64 *st)
{
	return venice_bsd6(IV3_SYS_LSTAT64, (word)path, (word)st, 0, 0, 0, 0);
}

static long
sys_chdir(const char *path)
{
	return venice_bsd6(IV3_SYS_CHDIR, (word)path, 0, 0, 0, 0, 0);
}

static long
sys_chmod(const char *path, int mode)
{
	return venice_bsd6(IV3_SYS_CHMOD, (word)path, (word)mode, 0, 0, 0, 0);
}

static long
sys_chown(const char *path, int uid, int gid)
{
	return venice_bsd6(IV3_SYS_CHOWN, (word)path, (word)uid, (word)gid, 0, 0, 0);
}

static long
sys_getpid(void)
{
	return venice_bsd6(IV3_SYS_GETPID, 0, 0, 0, 0, 0, 0);
}

static long
sys_reboot(int howto)
{
	return venice_bsd6(IV3_SYS_REBOOT, (word)howto, 0, 0, 0, 0, 0);
}

static long
sys_symlink(const char *target, const char *path)
{
	return venice_bsd6(IV3_SYS_SYMLINK, (word)target, (word)path, 0, 0, 0, 0);
}

static long
sys_execve(const char *path, char *const argv[], char *const envp[])
{
	return venice_bsd6(IV3_SYS_EXECVE, (word)path, (word)argv, (word)envp, 0, 0, 0);
}

static long
sys_dup2(long from, long to)
{
	return venice_bsd6(IV3_SYS_DUP2, (word)from, (word)to, 0, 0, 0, 0);
}

static long
sys_gettimeofday(struct iv3_timeval *tv)
{
	return venice_bsd6(IV3_SYS_GETTIMEOFDAY, (word)tv, 0, 0, 0, 0, 0);
}

static long
sys_settimeofday(const struct iv3_timeval *tv)
{
	return venice_bsd6(IV3_SYS_SETTIMEOFDAY, (word)tv, 0, 0, 0, 0, 0);
}

static long
sys_mkdir(const char *path, int mode)
{
	return venice_bsd6(IV3_SYS_MKDIR, (word)path, (word)mode, 0, 0, 0, 0);
}

static long
sys_mount(const char *type, const char *dir, int flags, const void *data)
{
	return venice_bsd6(IV3_SYS_MOUNT, (word)type, (word)dir, (word)flags, (word)data, 0, 0);
}

static long
sys_sysctlbyname(const char *name, void *oldp, size_t *oldlenp, const void *newp, size_t newlen)
{
	return venice_bsd6(IV3_SYS_SYSCTLBYNAME, (word)name, (word)iv3_strlen(name),
	    (word)oldp, (word)oldlenp, (word)newp, (word)newlen);
}

static long
sys_stat64(const char *path, struct iv3_stat64 *st)
{
	return venice_bsd6(IV3_SYS_STAT64, (word)path, (word)st, 0, 0, 0, 0);
}

static long
sys_getdirentries64(long fd, void *buf, size_t len, int64_t *pos)
{
	return venice_bsd6(IV3_SYS_GETDIRENTRIES64, (word)fd, (word)buf, (word)len, (word)pos, 0, 0);
}

static int
write_all(long fd, const char *buf, size_t len)
{
	size_t done = 0u;
	unsigned interrupted = 0u;
	while (done < len) {
		long n = sys_write(fd, buf + done, len - done);
		if (n == -IV3_EINTR && ++interrupted < IV3_MAX_RETRY) {
			continue;
		}
		if (n <= 0 || (size_t)n > len - done) {
			return -1;
		}
		done += (size_t)n;
	}
	return 0;
}

static void
log_line(const char *buf, size_t len)
{
	(void)write_all(1, buf, len);
}

static int
timed_wait(struct iv3_timeval *delay)
{
	for (unsigned i = 0u; i < IV3_MAX_RETRY; i++) {
		delay->tv_sec = IV3_WAIT_SECS;
		delay->tv_usec = 0;
		delay->pad = 0;
		long rc = venice_bsd6(IV3_SYS_SELECT, 0, 0, 0, 0, (word)delay, 0);
		if (rc == 0) {
			return 1;
		}
		if (rc != -IV3_EINTR) {
			break;
		}
	}
	for (unsigned i = 0u; i < IV3_MAX_RETRY; i++) {
		long rc = venice_bsd6(IV3_SYS_POLL, 0, 0, IV3_WAIT_SECS * 1000, 0, 0, 0);
		if (rc == 0) {
			return 1;
		}
		if (rc != -IV3_EINTR) {
			break;
		}
	}
	return 0;
}

static void
wait_interval(struct iv3_timeval *delay)
{
	while (!timed_wait(delay)) {
		(void)venice_bsd6(IV3_SYS_SIGSUSPEND_NOCANCEL, 0, 0, 0, 0, 0, 0);
	}
}

/* Never returns when PID 1: emits init-v2-compatible heartbeat lines cleanly until loader return. */
static void
heartbeat_loop(uint32_t milestone, uint32_t do_halt)
{
	char line[160];
	struct iv3_timeval delay;

	if (milestone > 0u) {
		char *p = line, *end = line + sizeof(line);
		p = iv3_append_str(p, end, "INIT-V8: milestone=");
		p = iv3_append_u64(p, end, (uint64_t)milestone);
		p = iv3_append_str(p, end, do_halt ? " action=halt\n" : " action=heartbeat\n");
		log_line(line, (size_t)(p - line));
	}

	if (do_halt) {
		(void)sys_reboot(IV3_RB_HALT);
	}

	uint64_t beat = 0u;
	for (;;) {
		char *p = line, *end = line + sizeof(line);
		p = iv3_append_str(p, end, "HAKIOS-VENICE-INIT pid=1 heartbeat=");
		p = iv3_append_u64(p, end, beat);
		p = iv3_append_str(p, end, "\n");
		log_line(line, (size_t)(p - line));
		wait_interval(&delay);
		if (beat < ~(uint64_t)0u) {
			beat++;
		}
	}
}

static void
maybe_stop(const struct iv3_boot_config *cfg, uint32_t milestone)
{
	if (cfg->init_stop == milestone) {
		heartbeat_loop(milestone, cfg->init_stop_halt);
	}
}

static long
read_whole_file(const char *path, char *buf, size_t cap)
{
	long fd = sys_open(path, IV3_O_RDONLY, 0);
	if (fd < 0) {
		return fd;
	}
	size_t got = 0u;
	while (got + 1u < cap) {
		long n = sys_read(fd, buf + got, cap - 1u - got);
		if (n == -IV3_EINTR) {
			continue;
		}
		if (n <= 0) {
			break;
		}
		got += (size_t)n;
	}
	if (got == cap - 1u) {
		char extra = 0;
		if (sys_read(fd, &extra, 1u) > 0) {
			while (got > 0u && buf[got - 1u] != '\n') {
				got--;
			}
		}
	}
	(void)sys_close(fd);
	buf[got] = '\0';
	return (long)got;
}

static int
copy_image_file(const char *rel_src, const char *dst, uint32_t mode, uint32_t uid, uint32_t gid)
{
	char src[IV3_MAX_PATH + 16];
	char *p = src, *end = src + sizeof(src);
	p = iv3_append_str(p, end, "/hakios");
	p = iv3_append_str(p, end, rel_src);
	if (p >= end) {
		return -1;
	}
	long in_fd = sys_open(src, IV3_O_RDONLY, 0);
	if (in_fd < 0) {
		return -1;
	}
	long out_fd = sys_open(dst, IV3_O_WRONLY | IV3_O_CREAT | IV3_O_TRUNC, (int)mode);
	if (out_fd < 0) {
		(void)sys_close(in_fd);
		return -1;
	}
	int ok = 1;
	for (;;) {
		long n = sys_read(in_fd, g_copy_buf, sizeof(g_copy_buf));
		if (n == -IV3_EINTR) {
			continue;
		}
		if (n < 0) {
			ok = 0;
			break;
		}
		if (n == 0) {
			break;
		}
		if (write_all(out_fd, (const char *)g_copy_buf, (size_t)n) != 0) {
			ok = 0;
			break;
		}
	}
	(void)sys_close(out_fd);
	(void)sys_close(in_fd);
	if (!ok) {
		return -1;
	}
	if (sys_chmod(dst, (int)mode) != 0 || sys_chown(dst, (int)uid, (int)gid) != 0) {
		return -1;
	}
	return 0;
}

int
venice_init_v3(void)
{
	char line[256];
	struct iv3_boot_config cfg;
	struct iv3_timeval delay;
	long pid;

	for (;;) {
		pid = sys_getpid();
		if (pid > 0 && pid <= 0x7fffffffL) {
			break;
		}
		wait_interval(&delay);
	}

	/* Non-PID-1 probe mode (used for host macOS ABI verification). */
	if (pid != 1) {
		char *p = line, *end = line + sizeof(line);
		p = iv3_append_str(p, end, "INIT-V8: pid=");
		p = iv3_append_i64(p, end, (int64_t)pid);
		p = iv3_append_str(p, end, " probe\n");
		return write_all(1, line, (size_t)(p - line)) == 0 ? 0 : 1;
	}

	/* Step 1: Open /dev/console on fd 0/1/2 and announce PID 1 startup. */
	{
		long cfd = sys_open("/dev/console", IV3_O_RDWR, 0);
		if (cfd < 0) {
			cfd = sys_open("/dev/console", IV3_O_WRONLY, 0);
		}
		if (cfd >= 0) {
			(void)sys_dup2(cfd, 0);
			(void)sys_dup2(cfd, 1);
			(void)sys_dup2(cfd, 2);
			if (cfd > 2) {
				(void)sys_close(cfd);
			}
		}
		char *p = line, *end = line + sizeof(line);
		p = iv3_append_str(p, end, "INIT-V8: pid=");
		p = iv3_append_i64(p, end, (int64_t)pid);
		p = iv3_append_str(p, end, " started\n");
		log_line(line, (size_t)(p - line));
	}

	/* Step 2: Read kern.bootargs via sysctlbyname. */
	{
		char bootargs[IV3_MAX_BOOTARGS];
		size_t blen = sizeof(bootargs) - 1u;
		long rc = sys_sysctlbyname("kern.bootargs", bootargs, &blen, NULL, 0u);
		if (rc == 0) {
			bootargs[blen < sizeof(bootargs) ? blen : sizeof(bootargs) - 1u] = '\0';
		} else {
			bootargs[0] = '\0';
		}
		iv3_parse_bootargs(bootargs, &cfg);
		maybe_stop(&cfg, 1u);

		char *p = line, *end = line + sizeof(line);
		p = iv3_append_str(p, end, "INIT-V8: step2 bootargs rc=");
		p = iv3_append_i64(p, end, (int64_t)rc);
		p = iv3_append_str(p, end, " root_dev=");
		p = iv3_append_str(p, end, cfg.root_dev);
		p = iv3_append_str(p, end, " rd_md0=");
		p = iv3_append_u64(p, end, (uint64_t)cfg.has_rd_md0);
		p = iv3_append_str(p, end, " init_stop=");
		p = iv3_append_u64(p, end, (uint64_t)cfg.init_stop);
		p = iv3_append_str(p, end, " epoch=");
		p = iv3_append_i64(p, end, cfg.epoch);
		p = iv3_append_str(p, end, "\n");
		log_line(line, (size_t)(p - line));
		maybe_stop(&cfg, 2u);
	}

	/* Step 3: Mount 24B119 OS APFS read-only on /flash. */
	{
		long mrc = sys_mount("apfs", "/flash", IV3_MNT_RDONLY, cfg.root_dev);
		char *p = line, *end = line + sizeof(line);
		p = iv3_append_str(p, end, "INIT-V8: step3 mount_os rc=");
		p = iv3_append_i64(p, end, (int64_t)mrc);
		p = iv3_append_str(p, end, " dev=");
		p = iv3_append_str(p, end, cfg.root_dev);
		p = iv3_append_str(p, end, "\n");
		log_line(line, (size_t)(p - line));
		maybe_stop(&cfg, 3u);
		if (mrc != 0) {
			heartbeat_loop(0u, 0u);
		}
	}

	// Step 4: Create synthetic /flash/hakios and alias staged_system_apps/*.app -> /flash/Applications/*.app.
	{
		static const char synth_hakios[] = "/flash/hakios";
		long sh_rc = sys_sysctlbyname("kern.apfs_synthetic", NULL, NULL,
		    synth_hakios, sizeof(synth_hakios) - 1u);
		uint32_t apps = 0u, bound = 0u;
		long dfd = sys_open("/flash/private/var/staged_system_apps", IV3_O_RDONLY | IV3_O_DIRECTORY, 0);
		int64_t pos = 0;
		while (dfd >= 0) {
			long n = sys_getdirentries64(dfd, g_dirent_buf, sizeof(g_dirent_buf), &pos);
			if (n <= 0) {
				break;
			}
			for (long at = 0; at + 21 <= n;) {
				struct iv3_dirent64 *de = (struct iv3_dirent64 *)(void *)(g_dirent_buf + at);
				if (de->d_reclen < 21u || at + (long)de->d_reclen > n) {
					break;
				}
				at += (long)de->d_reclen;
				if ((size_t)de->d_namlen > (size_t)de->d_reclen - 21u) {
					continue;
				}
				char spec[IV3_MAX_SYNTH_SPEC];
				if (iv3_build_synth_alias(de->d_name, (size_t)de->d_namlen, spec, sizeof(spec)) == 0) {
					apps++;
					long arc = sys_sysctlbyname("kern.apfs_synthetic", NULL, NULL,
					    spec, iv3_strlen(spec));
					if (arc == 0 || arc == -IV3_EEXIST) {
						bound++;
					}
				}
			}
		}
		if (dfd >= 0) {
			(void)sys_close(dfd);
		}
		char *p = line, *end = line + sizeof(line);
		p = iv3_append_str(p, end, "INIT-V8: step4 synth_hakios=");
		p = iv3_append_i64(p, end, (int64_t)sh_rc);
		p = iv3_append_str(p, end, " staged_apps=");
		p = iv3_append_u64(p, end, (uint64_t)apps);
		p = iv3_append_str(p, end, " bound=");
		p = iv3_append_u64(p, end, (uint64_t)bound);
		p = iv3_append_str(p, end, "\n");
		log_line(line, (size_t)(p - line));
		maybe_stop(&cfg, 4u);
	}

	/* Step 5: Bind-overlay curated LaunchDaemons & empty dirs onto /flash/System/Library/{...}. */
	{
		long r_ld  = sys_mount("bindfs", "/flash/System/Library/LaunchDaemons",     IV3_MNT_RDONLY, "/hakios/LaunchDaemons");
		long r_nld = sys_mount("bindfs", "/flash/System/Library/NanoLaunchDaemons", IV3_MNT_RDONLY, "/hakios/empty");
		long r_la  = sys_mount("bindfs", "/flash/System/Library/LaunchAngels",      IV3_MNT_RDONLY, "/hakios/LaunchAngels");
		long r_xpc = sys_mount("bindfs", "/flash/System/Library/xpc",               IV3_MNT_RDONLY, "/hakios/xpc");

		char *p = line, *end = line + sizeof(line);
		p = iv3_append_str(p, end, "INIT-V8: step5 bindfs ld=");
		p = iv3_append_i64(p, end, (int64_t)r_ld);
		p = iv3_append_str(p, end, " nld=");
		p = iv3_append_i64(p, end, (int64_t)r_nld);
		p = iv3_append_str(p, end, " la=");
		p = iv3_append_i64(p, end, (int64_t)r_la);
		p = iv3_append_str(p, end, " xpc=");
		p = iv3_append_i64(p, end, (int64_t)r_xpc);
		p = iv3_append_str(p, end, "\n");
		log_line(line, (size_t)(p - line));
		maybe_stop(&cfg, 5u);
	}

	/* Step 6: Pivot root via kern.hakios_switch_root and chdir("/"). */
	{
		static const char sw_arg[] = "/flash private/preboot";
		long sw_rc = sys_sysctlbyname("kern.hakios_switch_root", NULL, NULL,
		    sw_arg, sizeof(sw_arg) - 1u);
		long cd_rc = (sw_rc == 0) ? sys_chdir("/") : -1;

		char *p = line, *end = line + sizeof(line);
		p = iv3_append_str(p, end, "INIT-V8: step6 switch_root=");
		p = iv3_append_i64(p, end, (int64_t)sw_rc);
		p = iv3_append_str(p, end, " chdir=");
		p = iv3_append_i64(p, end, (int64_t)cd_rc);
		p = iv3_append_str(p, end, "\n");
		log_line(line, (size_t)(p - line));
		maybe_stop(&cfg, 6u);
		if (sw_rc != 0) {
			heartbeat_loop(0u, 0u);
		}
	}

	/* Step 7: Mount Cryptex1,SystemOS (c=1) & Cryptex1,AppOS (c=2) read-only. */
	{
		char spec_os[IV3_MAX_DEVNAME + 16];
		char spec_app[IV3_MAX_DEVNAME + 16];
		long c1_rc = -1, c2_rc = -1;
		if (iv3_build_container_spec(cfg.root_dev, 1u, spec_os, sizeof(spec_os)) == 0) {
			c1_rc = sys_mount("apfs", "/private/preboot/Cryptexes/OS", IV3_MNT_RDONLY, spec_os);
		}
		if (iv3_build_container_spec(cfg.root_dev, 2u, spec_app, sizeof(spec_app)) == 0) {
			c2_rc = sys_mount("apfs", "/private/preboot/Cryptexes/App", IV3_MNT_RDONLY, spec_app);
		}
		struct iv3_stat64 st;
		long dsc_rc = sys_stat64("/System/Cryptexes/OS/System/Library/Caches/com.apple.dyld", &st);

		char *p = line, *end = line + sizeof(line);
		p = iv3_append_str(p, end, "INIT-V8: step7 cryptex_os=");
		p = iv3_append_i64(p, end, (int64_t)c1_rc);
		p = iv3_append_str(p, end, " cryptex_app=");
		p = iv3_append_i64(p, end, (int64_t)c2_rc);
		p = iv3_append_str(p, end, " dyld_dir=");
		p = iv3_append_i64(p, end, (int64_t)dsc_rc);
		p = iv3_append_str(p, end, "\n");
		log_line(line, (size_t)(p - line));
		maybe_stop(&cfg, 7u);
	}

	/* Step 8: Re-bind /private/preboot/hakios onto synthetic /hakios. */
	{
		long rb_rc = sys_mount("bindfs", "/hakios", IV3_MNT_RDONLY, "/private/preboot/hakios");
		char *p = line, *end = line + sizeof(line);
		p = iv3_append_str(p, end, "INIT-V8: step8 rebind_hakios=");
		p = iv3_append_i64(p, end, (int64_t)rb_rc);
		p = iv3_append_str(p, end, "\n");
		log_line(line, (size_t)(p - line));
		maybe_stop(&cfg, 8u);
	}

	/* Step 9: Mount writable APFS (/dev/ufs_unixnu_data if var_apfs=1) or fallback ramfs on /private/var. */
	{
		struct iv3_stat64 st_var, st_root, st_ent;
		long a_rc = -1, fallback_rc = 0, r_rc = 0;
		int use_apfs = 0;
		uint32_t created_dirs = 0u, skipped_existing = 0u, links = 0u, files = 0u, markers = 0u, errs = 0u;
		uint32_t l10n_applied = 0u;

		if (cfg.var_apfs == 1u) {
			a_rc = sys_mount("apfs", "/private/var", 0, IV3_DATA_APFS_DEV);
			if (a_rc == 0 &&
			    sys_stat64("/private/var", &st_var) == 0 &&
			    sys_stat64("/", &st_root) == 0 &&
			    st_var.st_dev != st_root.st_dev) {
				use_apfs = 1;
			} else {
				fallback_rc = (a_rc != 0) ? a_rc : -1;
			}
		}
		if (!use_apfs) {
			r_rc = sys_mount("ramfs", "/private/var", 0, NULL);
		}
		if (use_apfs || r_rc == 0) {
			long skel_len = read_whole_file("/hakios/etc/var.skel", g_skel_buf, sizeof(g_skel_buf));
			if (skel_len > 0) {
				const char *cur = g_skel_buf;
				const char *end_buf = g_skel_buf + skel_len;
				while (cur < end_buf) {
					const char *nl = cur;
					while (nl < end_buf && *nl != '\n') {
						nl++;
					}
					struct iv3_skel_entry ent;
					if (iv3_parse_skel_line(cur, (size_t)(nl - cur), &ent) == 0) {
						if (ent.kind == IV3_SKEL_DIR) {
							if (use_apfs && !iv3_should_seed_entry(sys_lstat64(ent.path, &st_ent))) {
								skipped_existing++;
							} else {
								long m = sys_mkdir(ent.path, (int)ent.mode);
								if ((m == 0 || m == -IV3_EEXIST) &&
								    sys_chmod(ent.path, (int)ent.mode) == 0 &&
								    sys_chown(ent.path, (int)ent.uid, (int)ent.gid) == 0) {
									created_dirs++;
								} else {
									errs++;
								}
							}
						} else if (ent.kind == IV3_SKEL_LINK) {
							if (use_apfs && !iv3_should_seed_entry(sys_lstat64(ent.path, &st_ent))) {
								skipped_existing++;
							} else {
								long s = sys_symlink(ent.source, ent.path);
								if (s == 0 || s == -IV3_EEXIST) {
									links++;
								} else {
									errs++;
								}
							}
						} else if (ent.kind == IV3_SKEL_FILE) {
							if (use_apfs && !iv3_should_seed_entry(sys_lstat64(ent.path, &st_ent))) {
								skipped_existing++;
							} else if (copy_image_file(ent.source, ent.path,
							    ent.mode, ent.uid, ent.gid) == 0) {
								files++;
							} else {
								errs++;
							}
						}
					} else {
						errs++;
					}
					cur = (nl < end_buf) ? (nl + 1) : end_buf;
				}
			} else {
				errs++;
			}

			/* logd .migrated markers (uid/gid 272 = _analyticsd/_logd). */
			const char *m_paths[3];
			m_paths[0] = "/private/var/db/diagnostics/.migrated";
			m_paths[1] = "/private/var/db/diagnostics/timesync/.migrated";
			m_paths[2] = "/private/var/db/uuidtext/.migrated";
			for (unsigned i = 0u; i < 3u; i++) {
				if (use_apfs && !iv3_should_seed_entry(sys_lstat64(m_paths[i], &st_ent))) {
					skipped_existing++;
					continue;
				}
				long mfd = sys_open(m_paths[i], IV3_O_WRONLY | IV3_O_CREAT, 0644);
				if (mfd >= 0) {
					(void)sys_close(mfd);
					if (sys_chown(m_paths[i], 272, 272) == 0) {
						markers++;
					} else {
						errs++;
					}
				} else {
					errs++;
				}
			}

			/* One-time Chinese localization migration guard on persistent APFS /private/var. */
			if (use_apfs && iv3_should_apply_l10n(sys_lstat64(IV3_L10N_SENTINEL_PATH, &st_ent))) {
				(void)sys_unlink(IV3_TZ_LOCALTIME_PATH);
				if (sys_symlink(IV3_TZ_SHANGHAI_TARGET, IV3_TZ_LOCALTIME_PATH) != 0) {
					errs++;
				}
				struct {
					const char *src;
					const char *dst;
					uint32_t uid;
					uint32_t gid;
				} l10n_seeds[3] = {
					{ "/var/mobile/Library/Preferences/.GlobalPreferences.plist",
					  "/private/var/mobile/Library/Preferences/.GlobalPreferences.plist", 501u, 501u },
					{ "/var/root/Library/Preferences/.GlobalPreferences.plist",
					  "/private/var/root/Library/Preferences/.GlobalPreferences.plist", 0u, 0u },
					{ "/var/preferences/com.apple.timed.plist",
					  "/private/var/preferences/com.apple.timed.plist", 0u, 0u },
				};
				for (unsigned i = 0u; i < 3u; i++) {
					if (iv3_should_seed_entry(sys_lstat64(l10n_seeds[i].dst, &st_ent))) {
						if (copy_image_file(l10n_seeds[i].src, l10n_seeds[i].dst,
						    0644u, l10n_seeds[i].uid, l10n_seeds[i].gid) != 0) {
							errs++;
						}
					}
				}
				long sfd = sys_open(IV3_L10N_SENTINEL_PATH, IV3_O_WRONLY | IV3_O_CREAT, 0644);
				if (sfd >= 0) {
					(void)write_all(sfd, "zh_CN\n", 6u);
					(void)sys_fsync(sfd);
					(void)sys_close(sfd);
					(void)sys_chmod(IV3_L10N_SENTINEL_PATH, 0644);
					(void)sys_chown(IV3_L10N_SENTINEL_PATH, 0, 0);
					l10n_applied = 1u;
				} else {
					errs++;
				}
			}
		}

		char *p = line, *end = line + sizeof(line);
		if (use_apfs) {
			p = iv3_append_str(p, end, "INIT-V8: step9 backend=apfs rc=0 created_dirs=");
			p = iv3_append_u64(p, end, (uint64_t)created_dirs);
			p = iv3_append_str(p, end, " skipped_existing=");
			p = iv3_append_u64(p, end, (uint64_t)skipped_existing);
			p = iv3_append_str(p, end, " links=");
			p = iv3_append_u64(p, end, (uint64_t)links);
			p = iv3_append_str(p, end, " files=");
			p = iv3_append_u64(p, end, (uint64_t)files);
			p = iv3_append_str(p, end, " markers=");
			p = iv3_append_u64(p, end, (uint64_t)markers);
			p = iv3_append_str(p, end, " errs=");
			p = iv3_append_u64(p, end, (uint64_t)errs);
			p = iv3_append_str(p, end, " l10n=");
			p = iv3_append_u64(p, end, (uint64_t)l10n_applied);
		} else {
			p = iv3_append_str(p, end, "INIT-V8: step9 backend=ramfs fallback_rc=");
			p = iv3_append_i64(p, end, (int64_t)fallback_rc);
			p = iv3_append_str(p, end, " rc=");
			p = iv3_append_i64(p, end, (int64_t)r_rc);
			p = iv3_append_str(p, end, " dirs=");
			p = iv3_append_u64(p, end, (uint64_t)created_dirs);
			p = iv3_append_str(p, end, " links=");
			p = iv3_append_u64(p, end, (uint64_t)links);
			p = iv3_append_str(p, end, " files=");
			p = iv3_append_u64(p, end, (uint64_t)files);
			p = iv3_append_str(p, end, " markers=");
			p = iv3_append_u64(p, end, (uint64_t)markers);
			p = iv3_append_str(p, end, " errs=");
			p = iv3_append_u64(p, end, (uint64_t)errs);
		}
		p = iv3_append_str(p, end, "\n");
		log_line(line, (size_t)(p - line));
		maybe_stop(&cfg, 9u);
	}

	/* Step 10: Raise kern.maxvnodes = min(32768, hw.memsize / 65536 + 1024). */
	{
		uint64_t memsize = 0u;
		size_t mlen = sizeof(memsize);
		long m_rc = sys_sysctlbyname("hw.memsize", &memsize, &mlen, NULL, 0u);
		uint32_t vnodes = (m_rc == 0 && mlen == sizeof(memsize))
		    ? iv3_compute_maxvnodes(memsize) : 1024u;
		int vn_val = (int)vnodes;
		long v_rc = (m_rc == 0)
		    ? sys_sysctlbyname("kern.maxvnodes", NULL, NULL, &vn_val, sizeof(vn_val)) : m_rc;

		char *p = line, *end = line + sizeof(line);
		p = iv3_append_str(p, end, "INIT-V8: step10 mem_mb=");
		p = iv3_append_u64(p, end, memsize >> 20);
		p = iv3_append_str(p, end, " maxvnodes=");
		p = iv3_append_u64(p, end, (uint64_t)vnodes);
		p = iv3_append_str(p, end, " rc=");
		p = iv3_append_i64(p, end, (int64_t)v_rc);
		p = iv3_append_str(p, end, "\n");
		log_line(line, (size_t)(p - line));
		maybe_stop(&cfg, 10u);
	}

	/* Step 11: Set wall-clock calendar floor and restrict /dev/console to its owner. */
	{
		int64_t target_sec = cfg.epoch;
		if (target_sec == 0) {
			char ver[256];
			size_t vlen = sizeof(ver) - 1u;
			if (sys_sysctlbyname("kern.version", ver, &vlen, NULL, 0u) == 0) {
				ver[vlen < sizeof(ver) ? vlen : sizeof(ver) - 1u] = '\0';
			} else {
				ver[0] = '\0';
			}
			target_sec = iv3_build_date_floor(ver);
		}
		struct iv3_timeval now = { 0, 0, 0 };
		(void)sys_gettimeofday(&now);
		long t_rc = 0;
		if (cfg.epoch > 0 || now.tv_sec < target_sec) {
			struct iv3_timeval tv = { target_sec, 0, 0 };
			t_rc = sys_settimeofday(&tv);
		}
		long cm_rc = sys_chmod("/dev/console", 0600);

		char *p = line, *end = line + sizeof(line);
		p = iv3_append_str(p, end, "INIT-V8: step11 clock=");
		p = iv3_append_i64(p, end, target_sec);
		p = iv3_append_str(p, end, " settime=");
		p = iv3_append_i64(p, end, (int64_t)t_rc);
		p = iv3_append_str(p, end, " chmod_console=");
		p = iv3_append_i64(p, end, (int64_t)cm_rc);
		p = iv3_append_str(p, end, "\n");
		log_line(line, (size_t)(p - line));
		maybe_stop(&cfg, 11u);
	}

	/* Step 12: Prefer stock 24C69 /sbin/launchd.darwin (fallback /sbin/launchd) and hand over PID 1 via execve. */
	{
		struct iv3_stat64 st_ld_darwin, st_ld, st_dy, st_xpc;
		long s_ld_darwin = sys_stat64(IV3_LAUNCHD_DARWIN_PATH, &st_ld_darwin);
		const char *exec_path = iv3_select_launchd_path(s_ld_darwin);
		long s_ld = (s_ld_darwin == 0L) ? s_ld_darwin : sys_stat64(IV3_LAUNCHD_PATH, &st_ld);
		int64_t ld_bytes = (s_ld_darwin == 0L) ? st_ld_darwin.st_size : (s_ld == 0L ? st_ld.st_size : -1);
		long s_dy = sys_stat64("/usr/lib/dyld", &st_dy);
		long s_xp = sys_stat64("/System/Library/xpc/launchd.plist", &st_xpc);

		char *p = line, *end = line + sizeof(line);
		p = iv3_append_str(p, end, "INIT-V8: step12 exec_path=");
		p = iv3_append_str(p, end, exec_path);
		p = iv3_append_str(p, end, " stat_launchd=");
		p = iv3_append_i64(p, end, (int64_t)s_ld);
		p = iv3_append_str(p, end, " bytes=");
		p = iv3_append_i64(p, end, ld_bytes);
		p = iv3_append_str(p, end, " stat_dyld=");
		p = iv3_append_i64(p, end, (int64_t)s_dy);
		p = iv3_append_str(p, end, " stat_xpc=");
		p = iv3_append_i64(p, end, (int64_t)s_xp);
		p = iv3_append_str(p, end, "\n");
		log_line(line, (size_t)(p - line));
		maybe_stop(&cfg, 12u);

		char *argv[2];
		argv[0] = (char *)"/sbin/launchd";
		argv[1] = NULL;

		char *envp[4];
		envp[0] = (char *)"PATH=/usr/bin:/bin:/usr/sbin:/sbin";
		envp[1] = (char *)"HOME=/var/root";
		envp[2] = (char *)"TERM=dumb";
		envp[3] = NULL;

		long ex_rc = sys_execve(exec_path, argv, envp);
		p = line;
		p = iv3_append_str(p, end, "INIT-V8: step12 execve(");
		p = iv3_append_str(p, end, exec_path);
		p = iv3_append_str(p, end, ") FAILED rc=");
		p = iv3_append_i64(p, end, (int64_t)ex_rc);
		p = iv3_append_str(p, end, "\n");
		log_line(line, (size_t)(p - line));
		heartbeat_loop(0u, 0u);
	}

	return 0;
}
