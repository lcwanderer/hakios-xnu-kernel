// SPDX-License-Identifier: BSD-2-Clause-Patent
// Freestanding core parsing and formatting primitives for init-v3.
// Zero dynamic allocation, zero libc dependency, zero signed overflow.
#include "init_v3_core.h"

size_t
iv3_strlen(const char *s)
{
	size_t n = 0u;
	if (!s) {
		return 0u;
	}
	while (s[n] != '\0') {
		n++;
	}
	return n;
}

int
iv3_strcmp(const char *a, const char *b)
{
	while (*a != '\0' && *a == *b) {
		a++;
		b++;
	}
	return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

int
iv3_strncmp(const char *a, const char *b, size_t n)
{
	for (size_t i = 0u; i < n; i++) {
		if (a[i] != b[i] || a[i] == '\0') {
			return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
		}
	}
	return 0;
}

void *
iv3_memcpy(void *dst, const void *src, size_t n)
{
	unsigned char *d = (unsigned char *)dst;
	const unsigned char *s = (const unsigned char *)src;
	for (size_t i = 0u; i < n; i++) {
		d[i] = s[i];
	}
	return dst;
}

void *
iv3_memset(void *dst, int c, size_t n)
{
	unsigned char *d = (unsigned char *)dst;
	for (size_t i = 0u; i < n; i++) {
		d[i] = (unsigned char)c;
	}
	return dst;
}

static int
iv3_is_space(char c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static int
iv3_parse_u64_strict(const char *s, size_t len, uint32_t radix, uint64_t max_val, uint64_t *out)
{
	uint64_t v = 0u;
	if (!s || len == 0u || !out || (radix != 8u && radix != 10u)) {
		return -1;
	}
	for (size_t i = 0u; i < len; i++) {
		char c = s[i];
		if (c < '0' || (uint32_t)(c - '0') >= radix) {
			return -1;
		}
		uint64_t digit = (uint64_t)(c - '0');
		if (digit > max_val || v > (max_val - digit) / (uint64_t)radix) {
			return -1;
		}
		v = v * (uint64_t)radix + digit;
	}
	*out = v;
	return 0;
}

static int
iv3_dev_char_ok(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
	       (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
}

int
iv3_build_root_dev(const char *raw_arg, char *out, size_t cap)
{
	if (!out || cap < sizeof(IV3_DEFAULT_ROOT_DEV)) {
		return -1;
	}
	if (!raw_arg || raw_arg[0] == '\0') {
		iv3_memcpy(out, IV3_DEFAULT_ROOT_DEV, sizeof(IV3_DEFAULT_ROOT_DEV));
		return 0;
	}
	const char *name = raw_arg;
	if (iv3_strncmp(name, "/dev/", 5u) == 0) {
		name += 5u;
	}
	size_t nlen = iv3_strlen(name);
	if (nlen == 0u || nlen + 6u > cap) {
		return -1;
	}
	/* Reject ".", "..", slashes, commas (APFS mount option injection), or control chars. */
	if (name[0] == '.' && (nlen == 1u || (nlen == 2u && name[1] == '.'))) {
		return -1;
	}
	for (size_t i = 0u; i < nlen; i++) {
		if (!iv3_dev_char_ok(name[i])) {
			return -1;
		}
	}
	iv3_memcpy(out, "/dev/", 5u);
	iv3_memcpy(out + 5u, name, nlen);
	out[5u + nlen] = '\0';
	return 0;
}

int
iv3_build_container_spec(const char *root_dev, uint32_t container_idx, char *out, size_t cap)
{
	if (!root_dev || root_dev[0] == '\0' || !out || cap < 8u || container_idx > 15u) {
		return -1;
	}
	size_t rlen = iv3_strlen(root_dev);
	if (rlen == 0u || rlen + 6u >= cap) {
		return -1;
	}
	char *p = out;
	char *end = out + cap;
	p = iv3_append_str(p, end, root_dev);
	p = iv3_append_str(p, end, ",c=");
	p = iv3_append_u64(p, end, (uint64_t)container_idx);
	if (p >= end) {
		return -1;
	}
	*p = '\0';
	return 0;
}

int
iv3_build_synth_alias(const char *app_name, size_t name_len, char *out, size_t cap)
{
	static const char p1[] = "/flash/Applications/";
	static const char p2[] = "=/flash/private/var/staged_system_apps/";
	if (!app_name || !out || name_len < 5u || name_len > 255u) {
		return -1;
	}
	if (iv3_strncmp(app_name + name_len - 4u, ".app", 4u) != 0) {
		return -1;
	}
	if (app_name[0] == '.') {
		return -1;
	}
	for (size_t i = 0u; i < name_len; i++) {
		unsigned char c = (unsigned char)app_name[i];
		if (c == '\0' || c == '/' || c == '=' || c < 0x20u || c == 0x7fu) {
			return -1;
		}
	}
	size_t need = (sizeof(p1) - 1u) + name_len + (sizeof(p2) - 1u) + name_len + 1u;
	if (need > cap) {
		return -1;
	}
	char *p = out;
	iv3_memcpy(p, p1, sizeof(p1) - 1u);
	p += sizeof(p1) - 1u;
	iv3_memcpy(p, app_name, name_len);
	p += name_len;
	iv3_memcpy(p, p2, sizeof(p2) - 1u);
	p += sizeof(p2) - 1u;
	iv3_memcpy(p, app_name, name_len);
	p += name_len;
	*p = '\0';
	return 0;
}

void
iv3_parse_bootargs(const char *bootargs, struct iv3_boot_config *cfg)
{
	if (!cfg) {
		return;
	}
	iv3_memset(cfg, 0, sizeof(*cfg));
	(void)iv3_build_root_dev(NULL, cfg->root_dev, sizeof(cfg->root_dev));
	if (!bootargs) {
		return;
	}

	const char *p = bootargs;
	while (*p != '\0') {
		while (*p != '\0' && iv3_is_space(*p)) {
			p++;
		}
		if (*p == '\0') {
			break;
		}
		const char *tok = p;
		while (*p != '\0' && !iv3_is_space(*p)) {
			p++;
		}
		size_t tlen = (size_t)(p - tok);

		if (tlen == 6u && iv3_strncmp(tok, "rd=md0", 6u) == 0) {
			cfg->has_rd_md0 = 1u;
		} else if (tlen == 10u && iv3_strncmp(tok, "var_apfs=1", 10u) == 0) {
			cfg->var_apfs = 1u;
		} else if (tlen > 10u && iv3_strncmp(tok, "root_apfs=", 10u) == 0) {
			char tmp[IV3_MAX_DEVNAME];
			size_t vlen = tlen - 10u;
			if (vlen < sizeof(tmp)) {
				iv3_memcpy(tmp, tok + 10u, vlen);
				tmp[vlen] = '\0';
				if (iv3_build_root_dev(tmp, cfg->root_dev, sizeof(cfg->root_dev)) == 0) {
					cfg->root_overridden = 1u;
				}
			}
		} else if (tlen > 10u && iv3_strncmp(tok, "init_stop=", 10u) == 0) {
			uint64_t val = 0u;
			if (iv3_parse_u64_strict(tok + 10u, tlen - 10u, 10u, 12u, &val) == 0) {
				cfg->init_stop = (uint32_t)val;
			}
		} else if (tlen > 15u && iv3_strncmp(tok, "init_stop_halt=", 15u) == 0) {
			uint64_t val = 0u;
			if (iv3_parse_u64_strict(tok + 15u, tlen - 15u, 10u, 1u, &val) == 0) {
				cfg->init_stop_halt = (uint32_t)val;
			}
		} else if (tlen > 6u && iv3_strncmp(tok, "epoch=", 6u) == 0) {
			uint64_t val = 0u;
			if (iv3_parse_u64_strict(tok + 6u, tlen - 6u, 10u, (uint64_t)(IV3_EPOCH_2100 - 1L), &val) == 0 &&
			    val > (uint64_t)IV3_EPOCH_MIN) {
				cfg->epoch = (int64_t)val;
			}
		}
	}
}

static int
iv3_path_valid(const char *s, size_t len, int require_private_var)
{
	if (!s || len == 0u || len >= IV3_MAX_PATH || s[0] != '/') {
		return 0;
	}
	for (size_t i = 0u; i < len; i++) {
		unsigned char c = (unsigned char)s[i];
		if (c == '\0' || c < 0x20u || c == 0x7fu) {
			return 0;
		}
		if (s[i] == '.' && i + 1u < len && s[i + 1u] == '.' &&
		    (i == 0u || s[i - 1u] == '/') &&
		    (i + 2u == len || s[i + 2u] == '/')) {
			return 0;
		}
	}
	if (require_private_var) {
		if (len < 13u || iv3_strncmp(s, "/private/var/", 13u) != 0) {
			return 0;
		}
	}
	return 1;
}

int
iv3_parse_skel_line(const char *line, size_t len, struct iv3_skel_entry *out)
{
	if (!out) {
		return -1;
	}
	iv3_memset(out, 0, sizeof(*out));
	out->kind = IV3_SKEL_BAD;
	if (!line) {
		return -1;
	}
	while (len > 0u && (line[len - 1u] == '\n' || line[len - 1u] == '\r')) {
		len--;
	}
	if (len == 0u || line[0] == '#') {
		out->kind = IV3_SKEL_SKIP;
		return 0;
	}

	const char *f[7];
	size_t flen[7];
	size_t nf = 0u;
	size_t start = 0u;
	for (size_t i = 0u; i <= len; i++) {
		if (i == len || line[i] == '\t') {
			if (nf >= 7u) {
				return -1;
			}
			f[nf] = line + start;
			flen[nf] = i - start;
			nf++;
			start = i + 1u;
		}
	}

	if (flen[0] != 1u) {
		return -1;
	}

	char tag = f[0][0];
	if (tag == 'd') {
		uint64_t mode = 0u, uid = 0u, gid = 0u;
		if (nf != 5u ||
		    iv3_parse_u64_strict(f[1], flen[1], 8u, 07777u, &mode) != 0 ||
		    iv3_parse_u64_strict(f[2], flen[2], 10u, 65535u, &uid) != 0 ||
		    iv3_parse_u64_strict(f[3], flen[3], 10u, 65535u, &gid) != 0 ||
		    !iv3_path_valid(f[4], flen[4], 1)) {
			return -1;
		}
		out->kind = IV3_SKEL_DIR;
		out->mode = (uint32_t)mode;
		out->uid = (uint32_t)uid;
		out->gid = (uint32_t)gid;
		iv3_memcpy(out->path, f[4], flen[4]);
		out->path[flen[4]] = '\0';
		return 0;
	}

	if (tag == 'l') {
		if (nf != 3u ||
		    flen[1] == 0u || flen[1] >= IV3_MAX_PATH ||
		    !iv3_path_valid(f[2], flen[2], 1)) {
			return -1;
		}
		for (size_t i = 0u; i < flen[1]; i++) {
			unsigned char c = (unsigned char)f[1][i];
			if (c == '\0' || c < 0x20u || c == 0x7fu) {
				return -1;
			}
		}
		out->kind = IV3_SKEL_LINK;
		iv3_memcpy(out->source, f[1], flen[1]);
		out->source[flen[1]] = '\0';
		iv3_memcpy(out->path, f[2], flen[2]);
		out->path[flen[2]] = '\0';
		return 0;
	}

	if (tag == 'f') {
		uint64_t mode = 0u, uid = 0u, gid = 0u;
		if (nf != 6u ||
		    iv3_parse_u64_strict(f[1], flen[1], 8u, 07777u, &mode) != 0 ||
		    iv3_parse_u64_strict(f[2], flen[2], 10u, 65535u, &uid) != 0 ||
		    iv3_parse_u64_strict(f[3], flen[3], 10u, 65535u, &gid) != 0 ||
		    !iv3_path_valid(f[4], flen[4], 1) ||
		    !iv3_path_valid(f[5], flen[5], 0)) {
			return -1;
		}
		out->kind = IV3_SKEL_FILE;
		out->mode = (uint32_t)mode;
		out->uid = (uint32_t)uid;
		out->gid = (uint32_t)gid;
		iv3_memcpy(out->path, f[4], flen[4]);
		out->path[flen[4]] = '\0';
		iv3_memcpy(out->source, f[5], flen[5]);
		out->source[flen[5]] = '\0';
		return 0;
	}

	return -1;
}

uint32_t
iv3_compute_maxvnodes(uint64_t memsize)
{
	uint64_t scaled = memsize / 65536ULL;
	if (scaled >= (uint64_t)(IV3_MAX_VNODES - 1024u)) {
		return IV3_MAX_VNODES;
	}
	return (uint32_t)(scaled + 1024ULL);
}

static int64_t
iv3_bd_number(const char **p, int max_digits)
{
	int64_t n = -1;
	for (int i = 0; i < max_digits && **p >= '0' && **p <= '9'; i++, (*p)++) {
		n = (n < 0 ? 0 : n * 10) + (int64_t)(**p - '0');
	}
	return n;
}

static void
iv3_bd_spaces(const char **p)
{
	while (**p == ' ') {
		(*p)++;
	}
}

int64_t
iv3_build_date_seconds(const char *version)
{
	static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
	const char *p = version;
	int64_t year, month = 0, day, hour, minute, second, days;
	int utc;

	if (!p) {
		return 0;
	}
	while (*p != '\0' && !(p[0] == ':' && p[1] == ' ')) {
		p++;
	}
	if (*p == '\0') {
		return 0;
	}
	p += 2;
	iv3_bd_spaces(&p);
	for (int i = 0; i < 3; i++, p++) {
		if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z'))) {
			return 0;
		}
	}
	iv3_bd_spaces(&p);
	for (int m = 0; m < 12 && month == 0; m++) {
		if (p[0] == months[3 * m] && p[1] == months[3 * m + 1] && p[2] == months[3 * m + 2]) {
			month = m + 1;
		}
	}
	if (month == 0) {
		return 0;
	}
	p += 3;
	iv3_bd_spaces(&p);
	day = iv3_bd_number(&p, 2);
	iv3_bd_spaces(&p);
	hour = iv3_bd_number(&p, 2);
	if (*p++ != ':') {
		return 0;
	}
	minute = iv3_bd_number(&p, 2);
	if (*p++ != ':') {
		return 0;
	}
	second = iv3_bd_number(&p, 2);
	if (day < 1 || day > 31 || hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 60 ||
	    *p != ' ') {
		return 0;
	}
	iv3_bd_spaces(&p);
	utc = (p[0] == 'U' && p[1] == 'T' && p[2] == 'C' && p[3] == ' ') ||
	      (p[0] == 'G' && p[1] == 'M' && p[2] == 'T' && p[3] == ' ');
	while (*p != '\0' && *p != ' ' && *p != ';') {
		p++;
	}
	iv3_bd_spaces(&p);
	year = iv3_bd_number(&p, 4);
	if (year < 2000 || year > 2099 || (*p != '\0' && *p != ';' && *p != ' ')) {
		return 0;
	}
	if (month <= 2) {
		year--;
	}
	days = year * 365 + year / 4 - year / 100 + year / 400 +
	       (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1 - 719468;
	return days * 86400 + hour * 3600 + minute * 60 + second - (utc ? 0 : 86400);
}

int64_t
iv3_build_date_floor(const char *version)
{
	int64_t built = iv3_build_date_seconds(version);
	return built > IV3_BUILD_DATE_FLOOR ? built : IV3_BUILD_DATE_FLOOR;
}

char *
iv3_append_str(char *p, char *end, const char *s)
{
	if (!p || !end || !s) {
		return p;
	}
	while (*s != '\0' && p + 1 < end) {
		*p++ = *s++;
	}
	if (p < end) {
		*p = '\0';
	}
	return p;
}

char *
iv3_append_u64(char *p, char *end, uint64_t val)
{
	char tmp[24];
	size_t n = 0u;
	if (!p || !end) {
		return p;
	}
	do {
		tmp[n++] = (char)('0' + (val % 10ULL));
		val /= 10ULL;
	} while (val != 0ULL && n < sizeof(tmp));
	while (n > 0u && p + 1 < end) {
		*p++ = tmp[--n];
	}
	if (p < end) {
		*p = '\0';
	}
	return p;
}

char *
iv3_append_i64(char *p, char *end, int64_t val)
{
	if (!p || !end) {
		return p;
	}
	if (val < 0) {
		if (p + 1 < end) {
			*p++ = '-';
		}
		uint64_t mag = 0ULL - (uint64_t)val;
		return iv3_append_u64(p, end, mag);
	}
	return iv3_append_u64(p, end, (uint64_t)val);
}

const char *
iv3_select_launchd_path(long stat_darwin_rc)
{
	return (stat_darwin_rc == 0L) ? IV3_LAUNCHD_DARWIN_PATH : IV3_LAUNCHD_PATH;
}

int
iv3_should_seed_entry(long lstat_rc)
{
	return lstat_rc != 0L ? 1 : 0;
}

int
iv3_should_apply_l10n(long sentinel_lstat_rc)
{
	return sentinel_lstat_rc != 0L ? 1 : 0;
}

int
iv3_is_l10n_seed_path(const char *path)
{
	if (!path) {
		return 0;
	}
	return iv3_strcmp(path, "/private/var/mobile/Library/Preferences/.GlobalPreferences.plist") == 0 ||
	       iv3_strcmp(path, "/private/var/root/Library/Preferences/.GlobalPreferences.plist") == 0 ||
	       iv3_strcmp(path, "/private/var/preferences/com.apple.timed.plist") == 0;
}
