/* SPDX-License-Identifier: APSL-2.0 */
/* Opt-in Fig v172 Phase 2 WLAN_EN/SOL ordering and read-only pin transition
 * trace helpers. All runtime flags default to 0 so existing v171 behavior and
 * p=1 stay completely untouched when wifi_p172 is omitted or 0.
 *
 * Bit interaction:
 *   bit 0 (0x01): on p=2, pulse WLAN_EN 0->1 before asserting SOL=1.
 *   bit 1 (0x02): on p=2, assert WLAN_EN=0x00 before QMP+CX corners (while
 *                 SOL=0 and S3C0.e=0), then release WLAN_EN=0x80 and assert
 *                 SOL=1 before the WSW poll. Implies bit 0 deferred SOL=1
 *                 ordering even when bit 0 is not explicitly set.
 *   bit 2 (0x04): on p=2, read-only WAKE#/WSW/CLKREQ# transition trace (zero
 *                 extra register writes), emitted as one compact <=148 B line.
 */
#ifndef VENICE_FIG_P172_H
#define VENICE_FIG_P172_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P172_WLAN_BEFORE_SOL  (1u << 0)
#define VENICE_P172_WLAN_LOW_PRE_QMP (1u << 1)
#define VENICE_P172_PIN_TRACE        (1u << 2)
#define VENICE_P172_MASK             0x07u
#define VENICE_P172_PIN_UNSET        0xffu
#define VENICE_P172_LOG_MAX_BYTES    148u

#define VENICE_P172_LOG_FMT \
	"VENICE-WIFI6-P172: p=2 flags=0x%x wk=pre:%u,qmp:%u,sol:%u,lo:%u,hi:%u,ref:%u,pre_p:%u,post_p:%u wsw=lo:%u,hi:%u clkreq=lo:%u,hi:%u\n"

struct venice_p172_trace {
	bool    initialized;
	uint8_t wk_pre;
	uint8_t wk_qmp;
	uint8_t wk_sol;
	uint8_t wk_lo;
	uint8_t wk_hi;
	uint8_t wk_ref;
	uint8_t wk_pre_p;
	uint8_t wk_post_p;
	uint8_t wsw_lo;
	uint8_t wsw_hi;
	uint8_t clkreq_lo;
	uint8_t clkreq_hi;
};

static inline uint32_t
venice_p172_sanitize(uint32_t raw)
{
	return raw & VENICE_P172_MASK;
}

static inline bool
venice_p172_defer_sol(uint32_t flags)
{
	uint32_t f = venice_p172_sanitize(flags);
	return (f & (VENICE_P172_WLAN_BEFORE_SOL | VENICE_P172_WLAN_LOW_PRE_QMP)) != 0u;
}

static inline bool
venice_p172_low_pre_qmp(uint32_t flags)
{
	return (venice_p172_sanitize(flags) & VENICE_P172_WLAN_LOW_PRE_QMP) != 0u;
}

static inline bool
venice_p172_trace_on(uint32_t flags)
{
	return (venice_p172_sanitize(flags) & VENICE_P172_PIN_TRACE) != 0u;
}

static inline void
venice_p172_trace_init(struct venice_p172_trace *t)
{
	t->initialized = true;
	t->wk_pre = VENICE_P172_PIN_UNSET;
	t->wk_qmp = VENICE_P172_PIN_UNSET;
	t->wk_sol = VENICE_P172_PIN_UNSET;
	t->wk_lo = VENICE_P172_PIN_UNSET;
	t->wk_hi = VENICE_P172_PIN_UNSET;
	t->wk_ref = VENICE_P172_PIN_UNSET;
	t->wk_pre_p = VENICE_P172_PIN_UNSET;
	t->wk_post_p = VENICE_P172_PIN_UNSET;
	t->wsw_lo = VENICE_P172_PIN_UNSET;
	t->wsw_hi = VENICE_P172_PIN_UNSET;
	t->clkreq_lo = VENICE_P172_PIN_UNSET;
	t->clkreq_hi = VENICE_P172_PIN_UNSET;
}

#endif
