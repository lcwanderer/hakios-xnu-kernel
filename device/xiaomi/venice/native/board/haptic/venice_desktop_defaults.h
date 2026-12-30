/* SPDX-License-Identifier: APSL-2.0 */
/* Venice defaults v2 — desktop-only peripheral & perf defaults (venice_desktop=1).
 *
 * Root cause fixed vs v1:
 *   venice-md0-24m.efi prepends a frozen base cmdline containing `bt=0`, `battery=0`,
 *   `rtc=0`, `thermal=0`, `haptic=0`, `buttons=0`, `adsp=0`, `backlight=0`, `cpufreq=0`,
 *   `ddr=0`, `sensors=0`, etc. BEFORE `extra_boot_arg` (`venice_desktop=1 ...`).
 *   Calling PE_parse_boot_argn(name, ...) across the full string matched the EFI prefix's
 *   `=0` tokens and silently disabled every desktop peripheral and perf knob.
 *
 * Semantics:
 *   - Find the LAST standalone token `venice_desktop=<val>` (or bare `venice_desktop`)
 *     in PE_boot_args(), honoring whitespace/NUL token boundaries.
 *   - If absent or value == 0: fall back identically to PE_parse_boot_argn(name, ...)
 *     so isolated non-desktop Wi-Fi/GPU diagnostic boots remain 100% untouched.
 *   - If present and nonzero (ending at `after`): scan ONLY `after` for the LAST
 *     standalone token `name=<val>` (decimal, 0x hex, optional leading '-' for i32).
 *     If found in `after`, return that explicit override; otherwise return desktop_val,
 *     completely ignoring any `name=0` in the frozen EFI prefix.
 *
 * Pure integer C, zero FP/SIMD, zero libc dependencies.
 */
#ifndef VENICE_DESKTOP_DEFAULTS_H
#define VENICE_DESKTOP_DEFAULTS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

extern char *PE_boot_args(void);

static inline bool __attribute__((unused))
vdd_is_ws(char c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static inline int __attribute__((unused))
vdd_hex_digit(char c)
{
	if (c >= '0' && c <= '9') {
		return (int)(c - '0');
	}
	if (c >= 'a' && c <= 'f') {
		return (int)(c - 'a' + 10);
	}
	if (c >= 'A' && c <= 'F') {
		return (int)(c - 'A' + 10);
	}
	return -1;
}

static inline bool __attribute__((unused))
vdd_parse_num(const char *p, const char *end, uint32_t *out, bool allow_neg)
{
	bool neg = false;
	uint64_t acc = 0u;
	uint64_t base = 10u;
	size_t digits = 0u;

	if (p >= end) {
		return false;
	}
	if (*p == '-') {
		if (!allow_neg) {
			return false;
		}
		neg = true;
		p++;
		if (p >= end) {
			return false;
		}
	}
	if ((size_t)(end - p) >= 2u && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
		base = 16u;
		p += 2;
	}
	while (p < end) {
		int d = vdd_hex_digit(*p);
		if (d < 0 || (uint64_t)d >= base) {
			return false;
		}
		acc = (acc * base + (uint64_t)d) & 0xffffffffULL;
		digits++;
		p++;
	}
	if (digits == 0u) {
		return false;
	}
	*out = neg ? (uint32_t)(0u - (uint32_t)acc) : (uint32_t)acc;
	return true;
}

static inline bool __attribute__((unused))
vdd_find_last(const char *s, const char *name, bool allow_neg,
    bool *has_val, uint32_t *val_out, const char **after_out)
{
	size_t klen = 0u;
	bool found = false;
	bool found_has_val = false;
	uint32_t found_val = 0u;
	const char *found_after = NULL;
	const char *p = s;

	if (s == NULL || name == NULL) {
		return false;
	}
	while (name[klen] != '\0') {
		klen++;
	}
	if (klen == 0u) {
		return false;
	}
	while (*p != '\0') {
		while (*p != '\0' && vdd_is_ws(*p)) {
			p++;
		}
		if (*p == '\0') {
			break;
		}
		const char *tok = p;
		while (*p != '\0' && !vdd_is_ws(*p)) {
			p++;
		}
		const char *end = p;
		size_t tlen = (size_t)(end - tok);
		if (tlen == klen) {
			size_t i = 0u;
			while (i < klen && tok[i] == name[i]) {
				i++;
			}
			if (i == klen) {
				found = true;
				found_has_val = false;
				found_val = 1u;
				found_after = end;
			}
		} else if (tlen > klen + 1u && tok[klen] == '=') {
			size_t i = 0u;
			while (i < klen && tok[i] == name[i]) {
				i++;
			}
			if (i == klen) {
				uint32_t parsed = 0u;
				if (vdd_parse_num(tok + klen + 1u, end, &parsed, allow_neg)) {
					found = true;
					found_has_val = true;
					found_val = parsed;
					found_after = end;
				}
			}
		}
	}
	if (found) {
		if (has_val != NULL) {
			*has_val = found_has_val;
		}
		if (val_out != NULL) {
			*val_out = found_val;
		}
		if (after_out != NULL) {
			*after_out = found_after;
		}
	}
	return found;
}

static inline const char * __attribute__((unused))
venice_desktop_after(void)
{
	const char *ba = PE_boot_args();
	bool has_val = false;
	uint32_t d = 0u;
	const char *after = NULL;

	if (!vdd_find_last(ba, "venice_desktop", false, &has_val, &d, &after)) {
		return NULL;
	}
	if (has_val && d == 0u) {
		return NULL;
	}
	return after;
}

static inline bool __attribute__((unused))
venice_desktop_enabled(void)
{
	return venice_desktop_after() != NULL;
}

static inline uint32_t __attribute__((unused))
venice_desktop_u32(const char *name, uint32_t desktop_val)
{
	const char *after = venice_desktop_after();
	if (after != NULL) {
		uint32_t v = desktop_val;
		if (vdd_find_last(after, name, false, NULL, &v, NULL)) {
			return v;
		}
		return desktop_val;
	}
	uint32_t v = 0u;
	(void)PE_parse_boot_argn(name, &v, sizeof(v));
	return v;
}

static inline int32_t __attribute__((unused))
venice_desktop_i32(const char *name, int32_t desktop_val)
{
	const char *after = venice_desktop_after();
	if (after != NULL) {
		uint32_t v = (uint32_t)desktop_val;
		if (vdd_find_last(after, name, true, NULL, &v, NULL)) {
			return (int32_t)v;
		}
		return desktop_val;
	}
	int32_t v = 0;
	(void)PE_parse_boot_argn(name, &v, sizeof(v));
	return v;
}

#endif /* VENICE_DESKTOP_DEFAULTS_H */
