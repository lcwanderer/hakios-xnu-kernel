/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Reusable Qualcomm PDC v3.2+ (0x30200) per-pin IRQ configuration helper.
 *
 * Verified against Linux drivers/irqchip/qcom-pdc.c:
 *   - PDC_VERSION_REG      = 0x1000
 *   - PDC_VERSION_3_2      = 0x30200
 *   - IRQ_i_CFG(pin)       = 0x110 + 4 * pin
 *   - IRQ_i_CFG_TYPE_MASK  = 0x7      (bits [2:0]: trigger type)
 *   - IRQ_i_CFG_IRQ_ENABLE = BIT(3)   (0x8: per-pin enable on PDC >= v3.2)
 *
 * SAFETY: Legacy bank offsets (< 0x110, e.g. IRQ_ENABLE_BANK at 0x10) are
 * XPU-protected on SM8950 and caused the r1029 early reset. This header NEVER
 * reads or writes any offset below 0x110.
 *
 * Shared by buttons_v5 (PDC_V32_PIN_BUTTONS = 1) and touch wakeup
 * (PDC_V32_PIN_TOUCH_WAKE = 126).
 */
#ifndef HAKIOS_PDC_V32_H
#define HAKIOS_PDC_V32_H

#include <stdbool.h>
#include <stdint.h>

#include "mmio.h"

#define PDC_V32_PHYS_BASE       0x0b220000UL
#define PDC_V32_MMIO_SIZE       0x00010000UL
#define PDC_V32_VERSION_REG     0x1000UL
#define PDC_V32_MIN_VERSION     0x00030200u
#define PDC_V32_SAFE_MIN_OFFSET 0x0110UL
#define PDC_V32_IRQ_CFG_BASE    0x0110UL
#define PDC_V32_IRQ_CFG(pin)    (PDC_V32_IRQ_CFG_BASE + 4UL * (uint32_t)(pin))
#define PDC_V32_MAX_PIN         955u    /* 0x110 + 4 * 955 = 0xffc < 0x1000 */

#define PDC_V32_TYPE_MASK       0x00000007u
#define PDC_V32_TYPE_LEVEL_LOW  0u
#define PDC_V32_TYPE_EDGE_FALL  2u
#define PDC_V32_TYPE_LEVEL_HIGH 4u
#define PDC_V32_TYPE_EDGE_RISE  6u
#define PDC_V32_TYPE_EDGE_BOTH  7u

#define PDC_V32_IRQ_ENABLE_BIT  (1u << 3)

#define PDC_V32_PIN_BUTTONS     1u
#define PDC_V32_PIN_TOUCH_WAKE  126u

struct pdc_v32_pin_state {
	uint32_t pin;
	uint32_t version;
	uint32_t orig_cfg;
	bool     saved;
	bool     modified;
};

static inline bool
pdc_v32_offset_safe(uint32_t offset)
{
	return offset >= PDC_V32_SAFE_MIN_OFFSET && offset < PDC_V32_MMIO_SIZE;
}

static inline bool
pdc_v32_pin_valid(uint32_t pin)
{
	return pin <= PDC_V32_MAX_PIN;
}

static inline uint32_t
pdc_v32_read_version(vm_offset_t base)
{
	if (base == 0) {
		return 0u;
	}
	return rd(base + PDC_V32_VERSION_REG);
}

static inline bool
pdc_v32_is_supported(vm_offset_t base, uint32_t *ver_out)
{
	uint32_t ver = pdc_v32_read_version(base);

	if (ver_out != NULL) {
		*ver_out = ver;
	}
	return ver >= PDC_V32_MIN_VERSION && ver != 0xffffffffu;
}

static inline bool
pdc_v32_read_pin_cfg(vm_offset_t base, uint32_t pin, uint32_t *cfg_out)
{
	uint32_t off;

	if (base == 0 || cfg_out == NULL || !pdc_v32_pin_valid(pin)) {
		return false;
	}
	if (!pdc_v32_is_supported(base, NULL)) {
		return false;
	}
	off = (uint32_t)PDC_V32_IRQ_CFG(pin);
	if (!pdc_v32_offset_safe(off)) {
		return false;
	}
	*cfg_out = rd(base + off);
	return true;
}

static inline bool
pdc_v32_save_pin(vm_offset_t base, uint32_t pin, struct pdc_v32_pin_state *st)
{
	uint32_t ver = 0u, off;

	if (base == 0 || st == NULL || !pdc_v32_pin_valid(pin)) {
		return false;
	}
	if (!pdc_v32_is_supported(base, &ver)) {
		return false;
	}
	off = (uint32_t)PDC_V32_IRQ_CFG(pin);
	if (!pdc_v32_offset_safe(off)) {
		return false;
	}
	st->pin = pin;
	st->version = ver;
	st->orig_cfg = rd(base + off);
	st->saved = true;
	st->modified = false;
	return true;
}

static inline bool
pdc_v32_disable_pin(vm_offset_t base, struct pdc_v32_pin_state *st)
{
	uint32_t off, cur;

	if (base == 0 || st == NULL || !st->saved || !pdc_v32_pin_valid(st->pin)) {
		return false;
	}
	off = (uint32_t)PDC_V32_IRQ_CFG(st->pin);
	if (!pdc_v32_offset_safe(off)) {
		return false;
	}
	cur = rd(base + off);
	wr(base + off, cur & ~PDC_V32_IRQ_ENABLE_BIT);
	st->modified = true;
	return true;
}

static inline bool
pdc_v32_configure_pin_type(vm_offset_t base, struct pdc_v32_pin_state *st, uint32_t trig_type)
{
	uint32_t off, next;

	if (base == 0 || st == NULL || !st->saved || !pdc_v32_pin_valid(st->pin)) {
		return false;
	}
	off = (uint32_t)PDC_V32_IRQ_CFG(st->pin);
	if (!pdc_v32_offset_safe(off)) {
		return false;
	}
	next = (st->orig_cfg & ~(PDC_V32_TYPE_MASK | PDC_V32_IRQ_ENABLE_BIT)) |
	       (trig_type & PDC_V32_TYPE_MASK);
	wr(base + off, next);
	st->modified = true;
	return true;
}

static inline bool
pdc_v32_enable_pin(vm_offset_t base, struct pdc_v32_pin_state *st)
{
	uint32_t off, cur;

	if (base == 0 || st == NULL || !st->saved || !pdc_v32_pin_valid(st->pin)) {
		return false;
	}
	off = (uint32_t)PDC_V32_IRQ_CFG(st->pin);
	if (!pdc_v32_offset_safe(off)) {
		return false;
	}
	cur = rd(base + off);
	wr(base + off, cur | PDC_V32_IRQ_ENABLE_BIT);
	st->modified = true;
	return true;
}

/*
 * Save orig_cfg, clear BIT(3), and program trigger type [2:0].
 * Caller invokes pdc_v32_enable_pin() after attaching the GIC handler.
 */
static inline bool
pdc_v32_prepare_pin(vm_offset_t base, uint32_t pin, uint32_t trig_type,
                    struct pdc_v32_pin_state *st)
{
	if (!pdc_v32_save_pin(base, pin, st)) {
		return false;
	}
	return pdc_v32_configure_pin_type(base, st, trig_type);
}

/* Convenience helper (e.g. touch wakeup on PDC_V32_PIN_TOUCH_WAKE = 126). */
static inline bool
pdc_v32_arm_pin(vm_offset_t base, uint32_t pin, uint32_t trig_type,
                struct pdc_v32_pin_state *st)
{
	if (!pdc_v32_prepare_pin(base, pin, trig_type, st)) {
		return false;
	}
	return pdc_v32_enable_pin(base, st);
}

/*
 * Quiesce-safe restore: clears BIT(3) first, restores exact saved IRQ_i_CFG,
 * reads back and verifies equality. Returns true iff readback == orig_cfg.
 */
static inline bool
pdc_v32_restore_pin(vm_offset_t base, struct pdc_v32_pin_state *st, uint32_t *readback_out)
{
	uint32_t off, rb = 0u;
	bool ok;

	if (readback_out != NULL) {
		*readback_out = 0u;
	}
	if (base == 0 || st == NULL || !st->saved || !pdc_v32_pin_valid(st->pin)) {
		return false;
	}
	off = (uint32_t)PDC_V32_IRQ_CFG(st->pin);
	if (!pdc_v32_offset_safe(off)) {
		return false;
	}
	if (st->modified) {
		wr(base + off, rd(base + off) & ~PDC_V32_IRQ_ENABLE_BIT);
		wr(base + off, st->orig_cfg);
	}
	rb = rd(base + off);
	if (readback_out != NULL) {
		*readback_out = rb;
	}
	ok = (rb == st->orig_cfg);
	st->modified = false;
	st->saved = false;
	return ok;
}

#endif /* HAKIOS_PDC_V32_H */
