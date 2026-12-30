/* SPDX-License-Identifier: APSL-2.0 */
/*
 * buttons_power_policy.h -- Pure, freestanding, host-testable Power + Volume
 * chord & short-tap (< 400 ms) screen sleep/wake policy for Xiaomi 18 (SM8950).
 *
 * Guarantees Stock iOS physical Side-Button + Volume UX:
 *   1. When screen is OFF (state != VSM_STATE_ACTIVE), Power button DOWN wakes
 *      VeniceScreenSM immediately and suppresses re-sleep on the matching UP.
 *   2. When screen is ON, Power button DOWN does NOT blank the screen, keeping
 *      the display active for SpringBoard standalone Power long-press and
 *      Power + Volume Up/Down shutdown / screenshot chords ("滑动来关机").
 *   3. Short tap-and-release (< 400 ms, without any Volume chord) sleeps the
 *      screen cleanly on Power button UP.
 *   4. Any overlap between Power and Volume Up/Down latches power_chord_latched
 *      until all three buttons are released, suppressing both screen-off on
 *      Power UP and unwanted audio volume steps during shutdown/screenshot chords.
 */
#ifndef HAKIOS_BUTTONS_POWER_POLICY_H
#define HAKIOS_BUTTONS_POWER_POLICY_H

#include <stdbool.h>
#include <stdint.h>

#define BTN_VSM_STATE_ACTIVE          0u
#define BTN_VSM_EVT_POWER_BTN_PRESS   1u
#define BTN_VSM_EVT_POWER_CHORD_CANCEL 8u
#define BTN_SCREEN_SM_SHORT_PRESS_MS  400u

enum btn_power_sm_action {
	BTN_PWR_ACT_NONE         = 0,
	BTN_PWR_ACT_WAKE_ON_DOWN = 1,
	BTN_PWR_ACT_SLEEP_ON_TAP = 2,
	BTN_PWR_ACT_CHORD_CANCEL = 3,
};

struct btn_power_chord_sm {
	bool power_chord_latched;
	bool power_woke_on_down;
};

static inline void
btn_power_chord_sm_reset(struct btn_power_chord_sm *sm)
{
	if (sm == (struct btn_power_chord_sm *)0) {
		return;
	}
	sm->power_chord_latched = false;
	sm->power_woke_on_down = false;
}

static inline enum btn_power_sm_action
btn_power_on_power_edge(struct btn_power_chord_sm *sm,
    bool pressed,
    bool screen_sm_enabled,
    bool screen_is_off,
    bool vol_any_active,
    bool held_valid,
    uint64_t held_ms)
{
	if (sm == (struct btn_power_chord_sm *)0) {
		return BTN_PWR_ACT_NONE;
	}
	if (pressed) {
		sm->power_woke_on_down = false;
		if (vol_any_active) {
			sm->power_chord_latched = true;
		}
		if (screen_sm_enabled && screen_is_off) {
			sm->power_woke_on_down = true;
			return BTN_PWR_ACT_WAKE_ON_DOWN;
		}
		return sm->power_chord_latched && screen_sm_enabled
		    ? BTN_PWR_ACT_CHORD_CANCEL : BTN_PWR_ACT_NONE;
	}

	/* Power button UP */
	bool woke = sm->power_woke_on_down;
	bool chord = sm->power_chord_latched || vol_any_active;
	sm->power_woke_on_down = false;
	if (!vol_any_active) {
		sm->power_chord_latched = false;
	}
	if (!screen_sm_enabled || woke || chord) {
		return BTN_PWR_ACT_NONE;
	}
	if (held_valid && held_ms < (uint64_t)BTN_SCREEN_SM_SHORT_PRESS_MS) {
		return BTN_PWR_ACT_SLEEP_ON_TAP;
	}
	return BTN_PWR_ACT_NONE;
}

/*
 * Called when Volume Up or Volume Down changes debounced state.
 * Returns true if a Power+Volume chord is active (caller must suppress volume steps
 * and, if newly latched while screen_sm_enabled, notify VSM_EVT_POWER_CHORD_CANCEL).
 */
static inline bool
btn_power_on_volume_edge(struct btn_power_chord_sm *sm,
    bool pressed,
    bool power_active,
    bool vol_up_down,
    bool vol_down_down,
    bool *newly_latched_out)
{
	if (newly_latched_out != (bool *)0) {
		*newly_latched_out = false;
	}
	if (sm == (struct btn_power_chord_sm *)0) {
		return power_active;
	}
	if (pressed && power_active) {
		if (!sm->power_chord_latched && newly_latched_out != (bool *)0) {
			*newly_latched_out = true;
		}
		sm->power_chord_latched = true;
	}
	bool chord = sm->power_chord_latched || power_active;
	if (!pressed && !power_active && !vol_up_down && !vol_down_down) {
		sm->power_chord_latched = false;
	}
	return chord;
}

#endif /* HAKIOS_BUTTONS_POWER_POLICY_H */
