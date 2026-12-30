/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v199 BAR0 remap-aperture fix & desktop EFI prefix-safe
 * BT bootarg parser.
 *
 * Pure inline helpers only (<stdbool.h>, <stddef.h>, <stdint.h>): zero MMIO
 * globals, zero sleep, zero libc/memcpy/memset, zero float, zero logging.
 *
 * Proven root causes fixed from r1382:
 *   1. s->mhi_bar_va only maps VENICE_BAR_PROBE_MAP_SIZE (0x4000, 16 KiB).
 *      The 512 KiB BAR0 remap aperture (0x80000..0xfffff) is mapped separately
 *      at s->mhi_win_va (s->mhi_win_sz = 0x80000). v197/v198 accessed
 *      s->mhi_bar_va + (0x80000 + (addr & 0x7ffff)), triggering an EL1 Data
 *      Abort inside venice_fig_dptx_setup(). Keep BAR_WIN_REG (0x3278) on
 *      bar_va and route the aperture access through win_va + win_off with
 *      explicit bounds validation.
 *   2. venice-md0-48m.efi prepends `bt=0 ...` before `venice_desktop=1 ...`
 *      in PE_boot_args(). PE_parse_boot_argn("bt", ...) matched the frozen
 *      prefix token, causing keep=0 while bt_uart_v17 resolved bt=3 via
 *      venice_desktop_defaults.h. Match venice_desktop_defaults.h verbatim.
 */
#ifndef VENICE_FIG_P199_H
#define VENICE_FIG_P199_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VENICE_P199_P186_KEEP_BT        0x01u
#define VENICE_P199_BAR_WIN_REG         0x3278u
#define VENICE_P199_BAR_WIN_BASE        0x40000000u
#define VENICE_P199_BAR_WIN_APERTURE    0x00080000u
#define VENICE_P199_BAR_WIN_MASK        0x0007ffffu

/* Translate an aperture-relative BAR0 offset (0x80000..0xfffff) into a
 * win_va-relative offset (0..0x7ffff), checking win_sz bounds safely. */
static inline bool
venice_p199_bar_win_off(uint32_t bar_off, uint32_t win_sz, uint32_t *out_win_off)
{
	if (out_win_off == NULL || bar_off < VENICE_P199_BAR_WIN_APERTURE || win_sz < 4u) {
		return false;
	}
	uint32_t win_off = bar_off - VENICE_P199_BAR_WIN_APERTURE;
	if (win_off > win_sz - 4u) {
		return false;
	}
	*out_win_off = win_off;
	return true;
}

static inline bool
venice_p199_bar_win_xlate(uint32_t reg_addr, uint32_t win_sz,
    uint32_t *out_win, uint32_t *out_win_off)
{
	if (out_win == NULL || out_win_off == NULL || reg_addr < VENICE_P199_BAR_WIN_APERTURE) {
		return false;
	}
	uint32_t bar_off = VENICE_P199_BAR_WIN_APERTURE + (reg_addr & VENICE_P199_BAR_WIN_MASK);
	if (!venice_p199_bar_win_off(bar_off, win_sz, out_win_off)) {
		return false;
	}
	*out_win = VENICE_P199_BAR_WIN_BASE | ((reg_addr >> 19) & 0x3fu);
	return true;
}

/* Windowed UMAC 32-bit read/write keeping BAR_WIN_REG (0x3278) on bar_va
 * and the remap aperture (addr & 0x7ffff) strictly on win_va. */
static inline bool
venice_p199_umac_rd32(uintptr_t bar_va, uintptr_t win_va, uint32_t win_sz,
    uint32_t addr, uint32_t *out_val,
    uint32_t (*rd32_fn)(void *ctx, uintptr_t va),
    void (*wr32_fn)(void *ctx, uintptr_t va, uint32_t val), void *ctx)
{
	uint32_t win = 0u, win_off = 0u;
	if (out_val == NULL || bar_va == 0u || win_va == 0u ||
	    rd32_fn == NULL || wr32_fn == NULL ||
	    !venice_p199_bar_win_xlate(addr, win_sz, &win, &win_off)) {
		return false;
	}
	uint32_t orig = rd32_fn(ctx, bar_va + VENICE_P199_BAR_WIN_REG);
	if (orig != win) {
		wr32_fn(ctx, bar_va + VENICE_P199_BAR_WIN_REG, win);
		if (rd32_fn(ctx, bar_va + VENICE_P199_BAR_WIN_REG) != win) {
			wr32_fn(ctx, bar_va + VENICE_P199_BAR_WIN_REG, orig);
			(void)rd32_fn(ctx, bar_va + VENICE_P199_BAR_WIN_REG);
			return false;
		}
	}
	*out_val = rd32_fn(ctx, win_va + win_off);
	if (orig != win) {
		wr32_fn(ctx, bar_va + VENICE_P199_BAR_WIN_REG, orig);
		(void)rd32_fn(ctx, bar_va + VENICE_P199_BAR_WIN_REG);
	}
	return true;
}

static inline bool
venice_p199_umac_wr32(uintptr_t bar_va, uintptr_t win_va, uint32_t win_sz,
    uint32_t addr, uint32_t val,
    uint32_t (*rd32_fn)(void *ctx, uintptr_t va),
    void (*wr32_fn)(void *ctx, uintptr_t va, uint32_t val), void *ctx)
{
	uint32_t win = 0u, win_off = 0u;
	if (bar_va == 0u || win_va == 0u ||
	    rd32_fn == NULL || wr32_fn == NULL ||
	    !venice_p199_bar_win_xlate(addr, win_sz, &win, &win_off)) {
		return false;
	}
	uint32_t orig = rd32_fn(ctx, bar_va + VENICE_P199_BAR_WIN_REG);
	if (orig != win) {
		wr32_fn(ctx, bar_va + VENICE_P199_BAR_WIN_REG, win);
		if (rd32_fn(ctx, bar_va + VENICE_P199_BAR_WIN_REG) != win) {
			wr32_fn(ctx, bar_va + VENICE_P199_BAR_WIN_REG, orig);
			(void)rd32_fn(ctx, bar_va + VENICE_P199_BAR_WIN_REG);
			return false;
		}
	}
	wr32_fn(ctx, win_va + win_off, val);
	(void)rd32_fn(ctx, win_va + win_off);
	if (orig != win) {
		wr32_fn(ctx, bar_va + VENICE_P199_BAR_WIN_REG, orig);
		(void)rd32_fn(ctx, bar_va + VENICE_P199_BAR_WIN_REG);
	}
	return true;
}

/* Bootarg tokenizer matching platform/venice-defaults-v2/include/venice_desktop_defaults.h */
static inline bool
venice_p199_is_ws(char c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static inline int
venice_p199_hex_digit(char c)
{
	if (c >= '0' && c <= '9') return (int)(c - '0');
	if (c >= 'a' && c <= 'f') return (int)(c - 'a' + 10);
	if (c >= 'A' && c <= 'F') return (int)(c - 'A' + 10);
	return -1;
}

static inline bool
venice_p199_parse_num(const char *p, const char *end, uint32_t *out, bool allow_neg)
{
	bool neg = false;
	uint64_t acc = 0u;
	uint64_t base = 10u;
	size_t digits = 0u;

	if (p >= end) return false;
	if (*p == '-') {
		if (!allow_neg) return false;
		neg = true;
		p++;
		if (p >= end) return false;
	}
	if ((size_t)(end - p) >= 2u && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
		base = 16u;
		p += 2;
	}
	while (p < end) {
		int d = venice_p199_hex_digit(*p);
		if (d < 0 || (uint64_t)d >= base) return false;
		acc = (acc * base + (uint64_t)d) & 0xffffffffULL;
		digits++;
		p++;
	}
	if (digits == 0u) return false;
	*out = neg ? (uint32_t)(0u - (uint32_t)acc) : (uint32_t)acc;
	return true;
}

static inline bool
venice_p199_find_last(const char *s, const char *name, bool allow_neg,
    bool *has_val, uint32_t *val_out, const char **after_out)
{
	size_t klen = 0u;
	bool found = false;
	bool found_has_val = false;
	uint32_t found_val = 0u;
	const char *found_after = NULL;
	const char *p = s;

	if (s == NULL || name == NULL) return false;
	while (name[klen] != '\0') klen++;
	if (klen == 0u) return false;

	while (*p != '\0') {
		while (*p != '\0' && venice_p199_is_ws(*p)) p++;
		if (*p == '\0') break;
		const char *tok = p;
		while (*p != '\0' && !venice_p199_is_ws(*p)) p++;
		const char *end = p;
		size_t tlen = (size_t)(end - tok);
		if (tlen == klen) {
			size_t i = 0u;
			while (i < klen && tok[i] == name[i]) i++;
			if (i == klen) {
				found = true;
				found_has_val = false;
				found_val = 1u;
				found_after = end;
			}
		} else if (tlen > klen + 1u && tok[klen] == '=') {
			size_t i = 0u;
			while (i < klen && tok[i] == name[i]) i++;
			if (i == klen) {
				uint32_t parsed = 0u;
				if (venice_p199_parse_num(tok + klen + 1u, end, &parsed, allow_neg)) {
					found = true;
					found_has_val = true;
					found_val = parsed;
					found_after = end;
				}
			}
		}
	}
	if (found) {
		if (has_val != NULL) *has_val = found_has_val;
		if (val_out != NULL) *val_out = found_val;
		if (after_out != NULL) *after_out = found_after;
	}
	return found;
}

/* Returns true iff BT is enabled under venice_desktop_defaults.h semantics:
 *   - Find LAST standalone venice_desktop=<val> (or bare venice_desktop) in args.
 *   - If present and nonzero: scan ONLY the substring after it for the LAST
 *     standalone bt=<val>; absent defaults to 3 (active), present honors bt!=0.
 *   - If absent or 0: fall back to (has_bt_arg && bt_arg != 0u). */
static inline bool
venice_p199_bootargs_bt_active(const char *args, bool has_bt_arg, uint32_t bt_arg)
{
	bool has_val = false;
	uint32_t d = 0u;
	const char *after = NULL;

	if (venice_p199_find_last(args, "venice_desktop", false, &has_val, &d, &after) &&
	    (!has_val || d != 0u)) {
		uint32_t bt_val = 3u;
		if (venice_p199_find_last(after, "bt", true, NULL, &bt_val, NULL)) {
			return bt_val != 0u;
		}
		return true;
	}
	return has_bt_arg && bt_arg != 0u;
}

static inline uint32_t
venice_p199_desktop_eff_p186(uint32_t p186_val, bool desk_mode_on,
    bool has_explicit_p186, const char *args, bool has_bt_arg, uint32_t bt_arg)
{
	if (desk_mode_on && !has_explicit_p186 &&
	    venice_p199_bootargs_bt_active(args, has_bt_arg, bt_arg)) {
		return p186_val | VENICE_P199_P186_KEEP_BT;
	}
	return p186_val;
}

#endif /* VENICE_FIG_P199_H */
