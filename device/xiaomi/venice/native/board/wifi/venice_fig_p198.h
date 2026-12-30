/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v198 combo BT rail survival, IEEE 802.11i M4 -> 0x5009
 * deferred key-install state machine, and wifi_net_unit auto-fallback helpers.
 *
 * Pure inline helpers only (<stdbool.h> and <stdint.h>): zero MMIO, zero
 * sleep, zero libc/memcpy/memset, zero float, zero logging side effects.
 * Zero fake keys, zero fake frames, zero SSID/PSK/key logging.
 */
#ifndef VENICE_FIG_P198_H
#define VENICE_FIG_P198_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P198_P186_KEEP_BT        0x01u
#define VENICE_P198_M4_WAIT_MS          20u
#define VENICE_P198_M4_POLL_US          1000u

#define VENICE_P198_KEY_DEF_FMT \
	"VENICE-WIFI6-KEY: st=%s ix=%u ci=%u fl=0x%x rc=%d ms=%u\n"
#define VENICE_P198_P173_DRAIN_FMT \
	"VENICE-WIFI6-P173-DRAIN: ok=%u mask=0x%x\n"

struct venice_p198_key_slot {
	bool     valid;
	uint8_t  bssid[6];
	uint8_t  key[16];
	uint32_t key_ix;
	uint32_t key_flags;
	uint32_t key_cipher;
	uint32_t txmic_len;
	uint32_t rxmic_len;
};

struct venice_p198_key_stage {
	bool ptk_installed;
	struct venice_p198_key_slot pending_ptk;
	struct venice_p198_key_slot pending_gtk;
};

static inline void
venice_p198_zero_volatile(uint8_t *p, uint32_t n)
{
	volatile uint8_t *vp = (volatile uint8_t *)p;
	for (uint32_t i = 0u; i < n; i++) {
		vp[i] = 0u;
	}
}

static inline void
venice_p198_copy_bytes(uint8_t *dst, const uint8_t *src, uint32_t n)
{
	for (uint32_t i = 0u; i < n; i++) {
		dst[i] = src[i];
	}
}

/* 1a. Auto-enable VENICE_P186_KEEP_BT (0x01) on desktop when BT is active and
 * wifi_p186 was not explicitly overridden on bootargs. */
static inline bool
venice_p198_bt_active_on_desktop(bool has_bt_arg, uint32_t bt_val, bool desk_enabled)
{
	if (has_bt_arg) {
		return bt_val != 0u;
	}
	return desk_enabled;
}

static inline uint32_t
venice_p198_desktop_eff_p186(uint32_t p186_val, bool desk_mode_on,
    bool has_explicit_p186, bool has_bt_arg, uint32_t bt_val, bool desk_enabled)
{
	if (desk_mode_on && !has_explicit_p186 &&
	    venice_p198_bt_active_on_desktop(has_bt_arg, bt_val, desk_enabled)) {
		return p186_val | VENICE_P198_P186_KEEP_BT;
	}
	return p186_val;
}

/* 1b. Never drain venice_cbc_p173_held immediately after Pass 2 goes resident;
 * hold shared WCN8841 BT/WLAN rails until venice_fig_resident_teardown(). */
static inline bool
venice_p198_should_drain_p173_post_pass2(bool resident_active, bool p173_active)
{
	return !resident_active && p173_active;
}

/* 2. IEEE 802.11i EAPOL M4 -> WMI 0x5009 deferred key-install state machine. */
static inline void
venice_p198_key_slot_wipe(struct venice_p198_key_slot *slot)
{
	if (!slot) return;
	venice_p198_zero_volatile(slot->key, (uint32_t)sizeof(slot->key));
	venice_p198_zero_volatile(slot->bssid, (uint32_t)sizeof(slot->bssid));
	slot->valid = false;
	slot->key_ix = 0u;
	slot->key_flags = 0u;
	slot->key_cipher = 0u;
	slot->txmic_len = 0u;
	slot->rxmic_len = 0u;
}

static inline void
venice_p198_key_stage_reset(struct venice_p198_key_stage *st)
{
	if (!st) return;
	venice_p198_key_slot_wipe(&st->pending_ptk);
	venice_p198_key_slot_wipe(&st->pending_gtk);
	st->ptk_installed = false;
}

/* Stage a pairwise or group key when !ptk_installed. Returns true if deferred
 * (caller must return 0 without sending 0x5009 yet), false if caller should
 * install immediately (e.g., post-association GTK rekey). */
static inline bool
venice_p198_key_stage_record(struct venice_p198_key_stage *st, bool is_group,
    const uint8_t bssid[6], const uint8_t key16[16], uint32_t key_ix,
    uint32_t key_flags, uint32_t key_cipher, uint32_t txmic_len, uint32_t rxmic_len)
{
	if (!st || !bssid || !key16) return false;
	if (st->ptk_installed) return false;
	struct venice_p198_key_slot *dst = is_group ? &st->pending_gtk : &st->pending_ptk;
	venice_p198_copy_bytes(dst->bssid, bssid, 6u);
	venice_p198_copy_bytes(dst->key, key16, 16u);
	dst->key_ix = key_ix;
	dst->key_flags = key_flags;
	dst->key_cipher = key_cipher;
	dst->txmic_len = txmic_len;
	dst->rxmic_len = rxmic_len;
	dst->valid = true;
	return true;
}

static inline bool
venice_p198_is_eapol_frame(const uint8_t *eth, uint32_t len)
{
	return eth != 0 && len >= 14u && eth[12] == 0x88u && eth[13] == 0x8eu;
}

static inline bool
venice_p198_should_flush_deferred_keys(const struct venice_p198_key_stage *st,
    const uint8_t *eth, uint32_t len)
{
	return st != 0 && st->pending_ptk.valid && venice_p198_is_eapol_frame(eth, len);
}

/* 3. Auto en1 fallback when USB-NCM owns en0 and wifi_net_unit was not explicit. */
static inline bool
venice_p198_should_retry_net_unit1(bool attached, uint32_t unit, bool explicit_unit)
{
	return !attached && unit == 0u && !explicit_unit;
}

static inline void
venice_p198_resolve_attached_unit(uint32_t initial_unit, bool attached_initial,
    bool explicit_unit, bool attached_retry1, uint32_t *out_unit, bool *out_attached)
{
	if (!out_unit || !out_attached) return;
	if (attached_initial) {
		*out_unit = initial_unit;
		*out_attached = true;
		return;
	}
	if (venice_p198_should_retry_net_unit1(attached_initial, initial_unit, explicit_unit) &&
	    attached_retry1) {
		*out_unit = 1u;
		*out_attached = true;
		return;
	}
	*out_unit = initial_unit;
	*out_attached = false;
}

#endif /* VENICE_FIG_P198_H */
