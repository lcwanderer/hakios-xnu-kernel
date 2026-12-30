/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v195 crash-fix & desktop quiet-log pure helpers.
 *
 * Pure inline helpers only (<stdbool.h> and <stdint.h>): zero MMIO, zero
 * sleep, zero libc/memcpy/memset, zero float, zero logging side effects. Zero
 * PMIC/VRM voltage rail mutations. Zero fake AP spoofing.
 *
 * Root causes fixed in wifi-v195 vs wifi-v194 (from live r1378 audit):
 *   1. CRITICAL NULL-pointer dereference kernel panic in venice_fig_bridge_push_scan():
 *        wifi-v194/src/board/wifi.c:9905 called hakios_sta_ask_scan(NULL).
 *        XNU bsd/dev/board/sta.c:411 unconditionally executes
 *        `asked_scan_what = *what;` while holding `sta_lock`, causing an
 *        immediate data abort at VA 0x0 on the first desktop boot with
 *        `wifi_sta_bridge=1` (r1378 froze right after the 13-channel active
 *        scan completed with 3 real APs and `SCAN-EV type=0x2 reason=0`).
 *        Fix: pass a zero-initialized `struct hakios_sta_scan req;` with
 *        `.passive = venice_p195_scan_req_passive(venice_opt_wifi_scan_active)`.
 *   2. Desktop verbose hex log suppression:
 *        r1378 captured 229,587 B on CDC dominated by `INITHEX` (333 lines),
 *        `STATS-HEX` (32 lines), `FWLOG-SCANHEX` (12 lines), `FWLOG-HEX`
 *        (8 lines), `FWLOG-RING` hex excerpts (8 lines), `27007-HEX` (3 lines),
 *        and `CHHEX0`/`CHAN*` hex dumps.
 *        Fix: default `wifi_hex=0` when `venice_opt_wifi_desktop != 0u`,
 *        keeping all concise summary lines (`P194-DESK`, `P195`, `P192`,
 *        `P193`, `SCAN-STAT`, `SCAN-DIAG`, `SCAN-IE`, `SCAN`, `BRIDGE`,
 *        `WMI-ERR`, `DPRX`, `DP-DIAG`, `STATS`, `FWLOG-RING` header, `HTC-STAT`,
 *        `CBC-D`), while allowing opt-in `wifi_hex=1` and leaving non-desktop
 *        logging 100% unchanged.
 */
#ifndef VENICE_FIG_P195_H
#define VENICE_FIG_P195_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P195_LOG_MAX_BYTES 148u
#define VENICE_P195_LOG_FMT \
	"VENICE-WIFI6-P195: desk=%u hex=%u scan_req=nonnull\n"

/* Returns whether verbose hex dump lines should be emitted.
 * - Explicit wifi_hex=<v> always wins (opt-in on desktop, opt-out off desktop).
 * - Otherwise desktop mode (desk_mode != 0) defaults quiet (false).
 * - Non-desktop invocations keep legacy verbose hex dumps (true). */
static inline bool
venice_p195_want_hex_dump(uint32_t desk_mode, bool has_wifi_hex, uint32_t wifi_hex_val)
{
	if (has_wifi_hex) {
		return wifi_hex_val != 0u;
	}
	return desk_mode == 0u;
}

/* Converts wifi_scan_active flag to hakios_sta_scan.passive safely. */
static inline bool
venice_p195_scan_req_passive(uint32_t scan_active)
{
	return scan_active == 0u;
}

/* Contract guard: hakios_sta_ask_scan() requires a non-NULL request pointer. */
static inline bool
venice_p195_scan_req_ok(const void *req_ptr)
{
	return req_ptr != (const void *)0;
}

#endif /* VENICE_FIG_P195_H */
