/* SPDX-License-Identifier: APSL-2.0 */
/*
 * SM8950 (venice) opt-in active Audio DSP TZ PIL loader & lifecycle helper (adsp=3).
 * Boot sequence verified against qcom_q6v5_pas.ko + mdt_loader.ko + pebble android.fdt:
 *   - PAS 36 (adsp_dtb @ 0xa1380000, 0x80000) + PAS 1 (adsp @ 0xa1400000, 0x5c00000)
 *   - AOSS QMP load_state adsp on/off + RPMh lcx.lvl / lmx.lvl level 384 -> 0 (v3/v4 RSC)
 *   - SMEM SMP2P 429/443 handshake, bounded DSP_READY/HANDOVER/FATAL poll, guaranteed
 *     tz_pas_shutdown(1) + tz_pas_shutdown(36) teardown & unwinding.
 */
#ifndef VENICE_ADSP_PIL_H
#define VENICE_ADSP_PIL_H

#include "cmd_db.h"
#include "ipc.h"
#include "mdt.h"
#include "smem.h"
#include "smp2p.h"

#ifndef VM_WIMG_COPYBACK
#define VM_WIMG_COPYBACK                2u      /* osfmk/arm/memory_types.h: Normal Write-Back (even < gDramBase) */
#endif
#ifndef VM_WIMG_WCOMB
#define VM_WIMG_WCOMB                   6u
#endif

#define VENICE_ADSP_PAS_ID              1u
#define VENICE_ADSP_DTB_PAS_ID          36u
#define VENICE_ADSP_DTB_PHYS            0xa1380000ULL
#define VENICE_ADSP_DTB_SIZE            0x00080000u
#define VENICE_ADSP_MEM_PHYS            0xa1400000ULL
#define VENICE_ADSP_MEM_SIZE            0x05c00000u

#define VENICE_RPMH_RSC_PHYS            0x18920000ULL
#define VENICE_RPMH_RSC_SIZE            0x00010000u
#define VENICE_RPMH_TCS_OFFSET          0x0d00u
#define VENICE_ADSP_RAIL_LEVEL          384u
#define VENICE_ADSP_XO_ON_VAL           3u
#define VENICE_ADSP_BCM_MAX_VOTE        0x6fffffffu
#define VENICE_ADSP_BCM_ZERO_VOTE       0x40000000u
#define VENICE_PIL_RPMH_MAX_CMDS        8u

#define VENICE_ADSP_MAX_SEGMENTS        64u
#define VENICE_ADSP_PIL_WAIT_MS_DEF     5000u
#define VENICE_ADSP_PIL_WAIT_MS_MAX     15000u
#define VENICE_ADSP_DEFER_MS_DEF        22000u
#define VENICE_ADSP_DEFER_MS_MAX        60000u
#define VENICE_ADSP_DEFER_POLL_MS       25u
#define VENICE_ADSP_STOP_WAIT_MS        1000u
#define VENICE_ADSP_STOP_WAIT_IRQ_MS    50u

#define VENICE_ADSP_SMP2P_THEIRS        443u
#define VENICE_ADSP_SMP2P_OURS          429u
#define VENICE_ADSP_SMP2P_CRASH         423u
#define VENICE_ADSP_GLINK_DESC_ITEM     478u
#define VENICE_ADSP_IPCC_SMP2P          2u

#define VENICE_PIL_DSP_FATAL            (1u << 0)
#define VENICE_PIL_DSP_READY            (1u << 1)
#define VENICE_PIL_DSP_HANDOVER         (1u << 2)
#define VENICE_PIL_DSP_STOP_ACK         (1u << 3)
#define VENICE_PIL_DSP_SHUTDOWN_ACK     (1u << 7)
#define VENICE_PIL_DSP_STOP             (1u << 0)

/* Standalone RPMh TCS offsets (mirroring board/rpmh.h without colliding with adsp.c macros). */
#define VENICE_PIL_RSC_DRV_ID           0x00u
#define VENICE_PIL_TCS_IRQ_ENABLE       0x00u
#define VENICE_PIL_TCS_IRQ_STATUS       0x04u
#define VENICE_PIL_TCS_IRQ_CLEAR        0x08u
#define VENICE_PIL_TCS_CTL_ENABLE       (1u << 16)
#define VENICE_PIL_TCS_CTL_TRIGGER      (1u << 24)
#define VENICE_PIL_MSGID_WRITE4_RSP     0x10108u
#define VENICE_PIL_RPMH_TRIES           2000u

extern void hakios_rpmh_lock(void);
extern void hakios_rpmh_unlock(void);
extern lck_mtx_t hakios_aop_mailbox_lock;
extern lck_mtx_t hakios_smem_alloc_lock;

struct venice_pil_rpmh_layout {
	uint32_t wait, control, status, cmd_enable, msgid, stride;
};

struct venice_pil_image_plan {
	uint32_t pas_id;
	uint64_t mem_pa;
	uint32_t mem_max_sz;
	uint32_t span_4k;
	uint32_t seg_count;
	uint32_t load_count;
	uint32_t bss_count;
	const uint8_t *hdr;
	uint64_t hdr_sz;
	bool hdr_owned;
	bool relocatable;
};

static struct {
	bool active;
	bool attached;
	bool pas36_inited;
	bool pas36_up;
	bool pas1_inited;
	bool pas1_up;
	bool qmp_on;
	bool rails_held;
	bool rails_dropped;
	bool bw_held;
	bool fatal;
	bool ready;
	bool handover;
	const char *fw_src;

	vm_offset_t dtb_hdr_page;
	vm_offset_t adsp_hdr_page;
	vm_offset_t aoss_va, aoss_map_va;
	uint32_t aoss_map_sz, aoss_box;
	vm_offset_t ipcc_va, ipcc_map_va;
	uint32_t ipcc_map_sz;
	vm_offset_t rsc_va, rsc_map_va;
	uint32_t rsc_map_sz, rsc_tcs_off;
	vm_offset_t cmd_db_va, cmd_db_map_va;
	uint32_t cmd_db_map_sz, cmd_db_sz;
	vm_offset_t smem_va, smem_map_va;
	uint32_t smem_map_sz, smem_sz;

	uint32_t rail_addr[2];
	uint32_t rail_hlvl[2];
	uint32_t xo_addr;
	uint32_t xo_rc;
	uint32_t lp0_addr;
	uint32_t lp0_val;
	int lp0_rc;
	uint32_t our_smp2p_off;
	uint32_t their_smp2p_off;
} v_pil;

static struct {
	volatile uint32_t running;
	volatile uint32_t stop;
	const struct hakios_board *board;
	uint32_t wait_ms;
	bool default_keep;
} v_pil_defer;

static void venice_adsp_probe_inner(const struct hakios_board *board, uint32_t mode, bool allow_defer);

static void
venice_pil_sleep_ms(uint32_t ms, bool irq_safe)
{
	if (ms == 0u) {
		return;
	}
	if (irq_safe || !ml_get_interrupts_enabled()) {
		for (uint32_t i = 0; i < ms; i++) {
			delay(1000);
		}
	} else {
		delay_for_interval(ms, NSEC_PER_MSEC);
	}
}

static void
venice_pil_sleep_us(uint32_t us, bool irq_safe)
{
	if (us == 0u) {
		return;
	}
	if (irq_safe || !ml_get_interrupts_enabled()) {
		delay((int)us);
	} else {
		delay_for_interval(us, NSEC_PER_USEC);
	}
}

static void
venice_pil_unmap_all(void)
{
	if (v_pil.cmd_db_map_va != 0) {
		venice_adsp_unmap(v_pil.cmd_db_map_va, v_pil.cmd_db_map_sz);
		v_pil.cmd_db_map_va = 0;
		v_pil.cmd_db_va = 0;
	}
	if (v_pil.rsc_map_va != 0) {
		venice_adsp_unmap(v_pil.rsc_map_va, v_pil.rsc_map_sz);
		v_pil.rsc_map_va = 0;
		v_pil.rsc_va = 0;
	}
	if (v_pil.aoss_map_va != 0) {
		venice_adsp_unmap(v_pil.aoss_map_va, v_pil.aoss_map_sz);
		v_pil.aoss_map_va = 0;
		v_pil.aoss_va = 0;
	}
	if (v_pil.ipcc_map_va != 0) {
		venice_adsp_unmap(v_pil.ipcc_map_va, v_pil.ipcc_map_sz);
		v_pil.ipcc_map_va = 0;
		v_pil.ipcc_va = 0;
	}
	if (v_pil.smem_map_va != 0) {
		venice_adsp_unmap(v_pil.smem_map_va, v_pil.smem_map_sz);
		v_pil.smem_map_va = 0;
		v_pil.smem_va = 0;
	}
}

static void
venice_pil_smem_wr32(uint32_t off, uint32_t val)
{
	if (v_pil.smem_va != 0 && off <= v_pil.smem_sz && 4u <= v_pil.smem_sz - off && (off & 3u) == 0u) {
		*(volatile uint32_t *)(uintptr_t)(v_pil.smem_va + off) = val;
	}
}

static uint32_t
venice_pil_smem_rd32(uint32_t off)
{
	if (v_pil.smem_va != 0 && off <= v_pil.smem_sz && 4u <= v_pil.smem_sz - off && (off & 3u) == 0u) {
		return *(const volatile uint32_t *)(uintptr_t)(v_pil.smem_va + off);
	}
	return 0u;
}

static struct hakios_smem
venice_pil_smem_area(void)
{
	struct hakios_smem area = {
		(const volatile uint8_t *)(uintptr_t)v_pil.smem_va,
		v_pil.smem_sz
	};
	return area;
}

static void
venice_pil_ring_aop(void)
{
	if (v_pil.ipcc_va != 0) {
		wr(v_pil.ipcc_va + IPCC_SEND, (IPCC_AOP << 16) | 0u);
	}
}

static void
venice_pil_ring_smp2p(void)
{
	if (v_pil.ipcc_va != 0) {
		wr(v_pil.ipcc_va + IPCC_SEND, (VENICE_IPCC_LPASS << 16) | VENICE_ADSP_IPCC_SMP2P);
	}
}

static bool
venice_pil_qmp_wait(uint32_t off, uint32_t expect, uint32_t ms)
{
	for (uint32_t i = 0; i < ms * 10u; i++) {
		if (rd(v_pil.aoss_va + off) == expect) {
			return true;
		}
		venice_pil_sleep_us(100u, false);
	}
	return rd(v_pil.aoss_va + off) == expect;
}

static bool
venice_pil_qmp_send(const char *text, bool irq_safe)
{
	uint32_t words[QMP_MESSAGE / 4] = { 0 };
	bool sent = false;

	if (v_pil.aoss_va == 0 || v_pil.ipcc_va == 0) {
		return false;
	}
	if (!irq_safe) {
		lck_mtx_lock(&hakios_aop_mailbox_lock);
	}
	if (v_pil.aoss_box == 0u) {
		if (irq_safe || rd(v_pil.aoss_va + QMP_MAGIC) != QMP_MAGIC_VALUE ||
		    rd(v_pil.aoss_va + QMP_VERSION) != 1u) {
			goto out;
		}
		uint32_t box = rd(v_pil.aoss_va + QMP_OUR_BOX);
		uint32_t bsz = rd(v_pil.aoss_va + QMP_OUR_BOX_SIZE);
		if (!qmp_box_usable(box, bsz, VENICE_AOSS_QMP_SIZE)) {
			goto out;
		}
		if (!(rd(v_pil.aoss_va + QMP_OUR_LINK) == QMP_UP &&
		      rd(v_pil.aoss_va + QMP_OUR_LINK_ACK) == QMP_UP &&
		      rd(v_pil.aoss_va + QMP_OUR_CHANNEL) == QMP_UP &&
		      rd(v_pil.aoss_va + QMP_THEIR_CHANNEL) == QMP_UP &&
		      rd(v_pil.aoss_va + QMP_OUR_CHANNEL_ACK) == QMP_UP)) {
			wr(v_pil.aoss_va + QMP_THEIR_LINK_ACK, rd(v_pil.aoss_va + QMP_THEIR_LINK));
			wr(v_pil.aoss_va + QMP_OUR_LINK, QMP_UP);
			venice_pil_ring_aop();
			if (!venice_pil_qmp_wait(QMP_OUR_LINK_ACK, QMP_UP, 1000u)) {
				wr(v_pil.aoss_va + QMP_OUR_LINK, QMP_DOWN);
				venice_pil_ring_aop();
				goto out;
			}
			wr(v_pil.aoss_va + QMP_OUR_CHANNEL, QMP_UP);
			venice_pil_ring_aop();
			if (!venice_pil_qmp_wait(QMP_THEIR_CHANNEL, QMP_UP, 1000u)) {
				wr(v_pil.aoss_va + QMP_OUR_CHANNEL, QMP_DOWN);
				wr(v_pil.aoss_va + QMP_OUR_LINK, QMP_DOWN);
				venice_pil_ring_aop();
				goto out;
			}
			wr(v_pil.aoss_va + QMP_THEIR_CHANNEL_ACK, QMP_UP);
			venice_pil_ring_aop();
			if (!venice_pil_qmp_wait(QMP_OUR_CHANNEL_ACK, QMP_UP, 1000u)) {
				wr(v_pil.aoss_va + QMP_OUR_CHANNEL, QMP_DOWN);
				wr(v_pil.aoss_va + QMP_OUR_LINK, QMP_DOWN);
				venice_pil_ring_aop();
				goto out;
			}
		}
		v_pil.aoss_box = box;
	}

	if (rd(v_pil.aoss_va + v_pil.aoss_box) != 0u) {
		goto out;
	}
	size_t n = strlen(text);
	if (n == 0u || n >= sizeof(words)) {
		goto out;
	}
	memcpy(words, text, n);
	for (uint32_t i = 0; i < (uint32_t)(sizeof(words) / sizeof(words[0])); i++) {
		wr(v_pil.aoss_va + v_pil.aoss_box + 4u + 4u * i, words[i]);
	}
	hakios_barrier();
	wr(v_pil.aoss_va + v_pil.aoss_box, QMP_MESSAGE);
	venice_pil_ring_aop();
	for (uint32_t i = 0; i < 10000u; i++) {
		if (rd(v_pil.aoss_va + v_pil.aoss_box) == 0u) {
			sent = true;
			break;
		}
		venice_pil_sleep_us(100u, irq_safe);
	}
out:
	if (!irq_safe) {
		lck_mtx_unlock(&hakios_aop_mailbox_lock);
	}
	return sent;
}

static bool
venice_pil_rpmh_send_n(const uint32_t *addr, const uint32_t *data, uint32_t count, bool irq_safe)
{
	if (v_pil.rsc_va == 0 || count == 0u || count > VENICE_PIL_RPMH_MAX_CMDS) {
		return false;
	}
	uint32_t drv_id = rd(v_pil.rsc_va + VENICE_PIL_RSC_DRV_ID);
	uint32_t major = (drv_id >> 16) & 0xffu;
	struct venice_pil_rpmh_layout lay = major >= 3u
	    ? (struct venice_pil_rpmh_layout){ 0x20u, 0x24u, 0x28u, 0x2cu, 0x34u, 24u }
	    : (struct venice_pil_rpmh_layout){ 0x10u, 0x14u, 0x18u, 0x1cu, 0x30u, 20u };
	vm_offset_t tcs = v_pil.rsc_va + v_pil.rsc_tcs_off;
	uint32_t cmd_mask = (1u << count) - 1u;
	bool done = false;

	if (!irq_safe) {
		hakios_rpmh_lock();
	}
	uint32_t irq_en = rd(tcs + VENICE_PIL_TCS_IRQ_ENABLE);
	for (uint32_t i = 0; rd(tcs + lay.status) == 0u; i++) {
		if (i > VENICE_PIL_RPMH_TRIES) {
			goto out_unlock;
		}
		venice_pil_sleep_us(100u, irq_safe);
	}
	wr(tcs + lay.control, rd(tcs + lay.control) & ~VENICE_PIL_TCS_CTL_TRIGGER);
	wr(tcs + lay.control, rd(tcs + lay.control) & ~VENICE_PIL_TCS_CTL_ENABLE);
	wr(tcs + VENICE_PIL_TCS_IRQ_CLEAR, 1u);
	for (uint32_t r = 0; r < count; r++) {
		wr(tcs + lay.msgid + lay.stride * r, VENICE_PIL_MSGID_WRITE4_RSP);
		wr(tcs + lay.msgid + lay.stride * r + 4u, addr[r]);
		wr(tcs + lay.msgid + lay.stride * r + 8u, data[r]);
	}
	wr(tcs + lay.wait, cmd_mask);
	wr(tcs + lay.cmd_enable, cmd_mask);
	wr(tcs + VENICE_PIL_TCS_IRQ_ENABLE, irq_en | 1u);
	wr(tcs + lay.control, VENICE_PIL_TCS_CTL_ENABLE);
	wr(tcs + lay.control, VENICE_PIL_TCS_CTL_ENABLE | VENICE_PIL_TCS_CTL_TRIGGER);
	for (uint32_t i = 0; i < VENICE_PIL_RPMH_TRIES && !done; i++) {
		done = (rd(tcs + VENICE_PIL_TCS_IRQ_STATUS) & 1u) != 0u;
		if (!done) {
			venice_pil_sleep_us(100u, irq_safe);
		}
	}
	wr(tcs + lay.control, rd(tcs + lay.control) & ~VENICE_PIL_TCS_CTL_TRIGGER);
	wr(tcs + lay.control, rd(tcs + lay.control) & ~VENICE_PIL_TCS_CTL_ENABLE);
	wr(tcs + lay.cmd_enable, 0u);
	wr(tcs + lay.wait, 0u);
	wr(tcs + VENICE_PIL_TCS_IRQ_CLEAR, 1u);
	wr(tcs + VENICE_PIL_TCS_IRQ_ENABLE, irq_en);

out_unlock:
	if (!irq_safe) {
		hakios_rpmh_unlock();
	}
	return done;
}

static bool
venice_pil_rpmh_send(const uint32_t addr[2], const uint32_t data[2], bool irq_safe)
{
	return venice_pil_rpmh_send_n(addr, data, 2u, irq_safe);
}

static bool
venice_pil_rails(uint32_t level, bool irq_safe)
{
	static const char *const names[2] = { "lcx.lvl", "lmx.lvl" };
	uint32_t values[2] = { 0u, 0u };

	if (v_pil.cmd_db_va == 0 || v_pil.rsc_va == 0) {
		return false;
	}
	const struct cmd_db_header *db = (const struct cmd_db_header *)(uintptr_t)v_pil.cmd_db_va;
	if (!hakios_cmd_db_valid(db)) {
		return false;
	}
	for (uint32_t r = 0; r < 2u; r++) {
		uint16_t levels[16];
		unsigned count = 0;
		uint32_t addr = hakios_cmd_db_levels(db, v_pil.cmd_db_sz, names[r], levels, 16u, &count);
		if (addr == 0u || (level != 0u && count == 0u)) {
			return false;
		}
		v_pil.rail_addr[r] = addr;
		if (level == 0u) {
			values[r] = 0u;
		} else {
			unsigned hlvl = count;
			for (unsigned l = 0; l < count; l++) {
				if (levels[l] >= level) {
					hlvl = l;
					break;
				}
			}
			if (hlvl >= count) {
				return false;
			}
			values[r] = hlvl;
		}
		v_pil.rail_hlvl[r] = values[r];
	}
	return venice_pil_rpmh_send(v_pil.rail_addr, values, irq_safe);
}

static void
venice_pil_vote_xo(bool irq_safe)
{
	uint32_t xo_en = 1u;
	PE_parse_boot_argn("adsp_xo", &xo_en, sizeof(xo_en));
	v_pil.xo_addr = 0u;
	v_pil.xo_rc = 0u;
	if (xo_en == 0u || v_pil.cmd_db_va == 0 || v_pil.rsc_va == 0) {
		return;
	}
	const struct cmd_db_header *db = (const struct cmd_db_header *)(uintptr_t)v_pil.cmd_db_va;
	if (!hakios_cmd_db_valid(db)) {
		return;
	}
	uint32_t addr = hakios_cmd_db_address(db, v_pil.cmd_db_sz, "xo.lvl");
	if (addr == 0u) {
		return;
	}
	v_pil.xo_addr = addr;
	uint32_t val = VENICE_ADSP_XO_ON_VAL;
	/* Never turn xo.lvl off on teardown because the AP/CPU shares XO_PAD. */
	v_pil.xo_rc = venice_pil_rpmh_send_n(&addr, &val, 1u, irq_safe) ? 1u : 2u;
}

static void
venice_pil_vote_bw(bool enable, bool irq_safe)
{
	if (enable) {
		uint32_t bw_en = 1u;
		PE_parse_boot_argn("adsp_bw", &bw_en, sizeof(bw_en));
		v_pil.lp0_addr = 0u;
		v_pil.lp0_val = 0u;
		v_pil.lp0_rc = 0;
		if (bw_en == 0u || v_pil.cmd_db_va == 0 || v_pil.rsc_va == 0) {
			return;
		}
		const struct cmd_db_header *db = (const struct cmd_db_header *)(uintptr_t)v_pil.cmd_db_va;
		if (!hakios_cmd_db_valid(db)) {
			return;
		}
		uint32_t addr = hakios_cmd_db_address(db, v_pil.cmd_db_sz, "LP0");
		if (addr == 0u) {
			return;
		}
		uint32_t val = VENICE_ADSP_BCM_MAX_VOTE;
		v_pil.lp0_addr = addr;
		v_pil.lp0_val = val;
		if (venice_pil_rpmh_send_n(&addr, &val, 1u, irq_safe)) {
			v_pil.bw_held = true;
			v_pil.lp0_rc = 1;
		} else {
			v_pil.lp0_rc = -1;
		}
		return;
	}
	if (v_pil.bw_held && v_pil.lp0_addr != 0u) {
		uint32_t addr = v_pil.lp0_addr;
		uint32_t val = VENICE_ADSP_BCM_ZERO_VOTE;
		v_pil.lp0_val = val;
		(void)venice_pil_rpmh_send_n(&addr, &val, 1u, irq_safe);
		v_pil.bw_held = false;
	}
}

static const uint8_t *
venice_pil_fw_get(const struct hakios_board *board, const char *name, uint64_t *size_out, bool *owned_out)
{
	const char *src = NULL;
	const uint8_t *data = venice_adsp_fw_resolve(board, name, true, size_out, owned_out, &src);
	if (data != NULL && src != NULL && strcmp(src, "none") != 0 &&
	    (v_pil.fw_src == NULL || strcmp(v_pil.fw_src, "none") == 0)) {
		v_pil.fw_src = src;
	}
	return data;
}

static void
venice_pil_fw_put(const uint8_t *data, uint64_t size, bool owned)
{
	if (owned && data != NULL && size != 0u) {
		kmem_free(kernel_map, (vm_offset_t)data, (vm_size_t)size);
	}
}

static void
venice_pil_trace_pause(uint32_t trace_ms)
{
	if (trace_ms != 0u) {
		venice_pil_sleep_ms(trace_ms, false);
	}
}

static void
venice_pil_free_hdr_pages(void)
{
	if (v_pil.adsp_hdr_page != 0 && !v_pil.pas1_inited) {
		kmem_free(kernel_map, v_pil.adsp_hdr_page, PAGE_SIZE);
		v_pil.adsp_hdr_page = 0;
	}
	if (v_pil.dtb_hdr_page != 0 && !v_pil.pas36_inited) {
		kmem_free(kernel_map, v_pil.dtb_hdr_page, PAGE_SIZE);
		v_pil.dtb_hdr_page = 0;
	}
}

static bool
venice_pil_plan_image(const struct hakios_board *board, uint32_t pas_id, const char *mdt_name,
    uint64_t mem_pa, uint32_t mem_max_sz, struct venice_pil_image_plan *plan, const char **err_out)
{
	uint32_t load_cnt = 0;
	uint32_t bss_cnt = 0;
	uint32_t hashes_sz = 0;
	uint64_t max_end = mem_pa;

	bzero(plan, sizeof(*plan));
	plan->pas_id = pas_id;
	plan->mem_pa = mem_pa;
	plan->mem_max_sz = mem_max_sz;
	plan->hdr = venice_pil_fw_get(board, mdt_name, &plan->hdr_sz, &plan->hdr_owned);
	if (plan->hdr == NULL) {
		*err_out = "fw_missing";
		return false;
	}
	plan->seg_count = mdt_segment_count(plan->hdr, plan->hdr_sz, VENICE_ADSP_MAX_SEGMENTS, PAGE_SIZE);
	if (plan->seg_count == 0u || !mdt_header_whole(plan->hdr, plan->seg_count, plan->hdr_sz, &hashes_sz)) {
		venice_pil_fw_put(plan->hdr, plan->hdr_sz, plan->hdr_owned);
		bzero(plan, sizeof(*plan));
		*err_out = "bad_mdt";
		return false;
	}
	for (uint32_t i = 0; i < plan->seg_count; i++) {
		struct elf_segment seg;
		mdt_segment(plan->hdr, i, &seg);
		if (!mdt_loaded(&seg)) {
			continue;
		}
		if (!mdt_within(&seg, mem_pa, mem_max_sz)) {
			venice_pil_fw_put(plan->hdr, plan->hdr_sz, plan->hdr_owned);
			bzero(plan, sizeof(*plan));
			*err_out = "seg_range";
			return false;
		}
		for (uint32_t j = 0; j < i; j++) {
			struct elf_segment prev;
			mdt_segment(plan->hdr, j, &prev);
			if (mdt_loaded(&prev) &&
			    !mdt_apart(seg.paddr, seg.memory_size, prev.paddr, prev.memory_size)) {
				venice_pil_fw_put(plan->hdr, plan->hdr_sz, plan->hdr_owned);
				bzero(plan, sizeof(*plan));
				*err_out = "seg_overlap";
				return false;
			}
		}
		load_cnt++;
		if (seg.file_size > 0u && (seg.flags & MDT_RELOCATABLE) != 0u) {
			plan->relocatable = true;
		}
		if (seg.file_size == 0u) {
			bss_cnt++;
		}
		uint64_t end = (uint64_t)seg.paddr + seg.memory_size;
		if (end > max_end) {
			max_end = end;
		}
	}
	if (load_cnt == 0u || max_end <= mem_pa || (max_end - mem_pa) > mem_max_sz) {
		venice_pil_fw_put(plan->hdr, plan->hdr_sz, plan->hdr_owned);
		bzero(plan, sizeof(*plan));
		*err_out = "seg_empty";
		return false;
	}
	plan->load_count = load_cnt;
	plan->bss_count = bss_cnt;
	plan->span_4k = (uint32_t)(((max_end - mem_pa) + 0xfffu) & ~0xfffULL);
	return true;
}

static bool
venice_pil_init_and_mem_setup(const struct venice_pil_image_plan *plan, bool *inited_flag,
    vm_offset_t *hdr_page_out, bool force_mem_setup, uint64_t *hdr_pa_out,
    int *init_rc_out, uint64_t *init_ans_out, int *mem_rc_out, uint64_t *mem_ans_out,
    const char **err_out, int *scm_rc_out)
{
	vm_offset_t hdr_page = 0;
	uint64_t ans = 0;
	int rc;

	*hdr_pa_out = 0u;
	*init_rc_out = 0;
	*init_ans_out = 0u;
	*mem_rc_out = 1; /* 1 = skipped (non-relocatable, matching qcom_mdt_pas_init) */
	*mem_ans_out = 0u;

	if (kmem_alloc(kernel_map, &hdr_page, PAGE_SIZE, KMA_KOBJECT | KMA_ZERO | KMA_DATA,
	    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS || hdr_page == 0) {
		*err_out = "hdr_alloc";
		return false;
	}
	uint64_t hdr_pa = kvtophys(hdr_page);
	if (hdr_pa == 0u) {
		kmem_free(kernel_map, hdr_page, PAGE_SIZE);
		*err_out = "hdr_pa";
		return false;
	}
	*hdr_pa_out = hdr_pa;
	memcpy((void *)hdr_page, plan->hdr, (size_t)plan->hdr_sz);
	hakios_cache_flush((uintptr_t)hdr_page, (uintptr_t)hdr_page + (uintptr_t)plan->hdr_sz);
	hakios_barrier();

	rc = hakios_scm_call(SCM_64 | SCM_SIP | SCM_PAS_INIT_IMAGE, SCM_VALUE_AND_BUFFER,
	    plan->pas_id, hdr_pa, 0u, &ans);
	*init_rc_out = rc;
	*init_ans_out = ans;
	if (rc != 0 || ans != 0u) {
		kmem_free(kernel_map, hdr_page, PAGE_SIZE);
		*scm_rc_out = rc != 0 ? rc : (int)ans;
		*err_out = "init_image";
		return false;
	}
	/* Keep metadata page pinned until PAS_SHUTDOWN unlocks it (prevents XPU UAF). */
	*inited_flag = true;
	*hdr_page_out = hdr_page;

	if (plan->relocatable || force_mem_setup) {
		ans = 0u;
		rc = hakios_scm_call(SCM_64 | SCM_SIP | SCM_PAS_MEM_SETUP, SCM_THREE_VALUES,
		    plan->pas_id, plan->mem_pa, plan->span_4k, &ans);
		*mem_rc_out = rc;
		*mem_ans_out = ans;
		if (rc != 0 || ans != 0u) {
			*scm_rc_out = rc != 0 ? rc : (int)ans;
			*err_out = "mem_setup";
			return false;
		}
	}
	return true;
}

static void
venice_pil_zero_io(vm_offset_t dst, uint32_t len)
{
	/* Volatile byte/qword zeroing avoids XNU _bzero (dc zva) regardless of WIMG mapping. */
	volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)dst;
	while (len > 0u && (((uintptr_t)p & 7u) != 0u)) {
		*p++ = 0u;
		len--;
	}
	volatile uint64_t *q = (volatile uint64_t *)(uintptr_t)p;
	while (len >= 8u) {
		*q++ = 0ull;
		len -= 8u;
	}
	p = (volatile uint8_t *)(uintptr_t)q;
	while (len > 0u) {
		*p++ = 0u;
		len--;
	}
}

static bool
venice_pil_copy_segments(const struct hakios_board *board, const struct venice_pil_image_plan *plan,
    const char *img_prefix, uint32_t wimg, const char **err_out)
{
	vm_offset_t region_map_va = 0;
	uint32_t region_map_sz = 0;
	vm_offset_t region_va = venice_adsp_map_unmappable(plan->mem_pa, plan->span_4k,
	    wimg, &region_map_va, &region_map_sz);
	if (region_va == 0) {
		*err_out = "seg_map";
		return false;
	}

	bool ok = true;
	for (uint32_t i = 0; i < plan->seg_count; i++) {
		struct elf_segment seg;
		mdt_segment(plan->hdr, i, &seg);
		if (!mdt_loaded(&seg)) {
			continue;
		}
		if ((uint64_t)seg.paddr < plan->mem_pa ||
		    (uint64_t)seg.paddr - plan->mem_pa > plan->span_4k ||
		    (uint64_t)seg.memory_size > plan->span_4k - ((uint64_t)seg.paddr - plan->mem_pa)) {
			*err_out = "seg_range";
			ok = false;
			break;
		}
		vm_offset_t seg_va = region_va + (vm_offset_t)((uint64_t)seg.paddr - plan->mem_pa);
		if (seg.file_size > 0u) {
			char bname[64];
			uint64_t bsz = 0;
			bool bowned = false;
			snprintf(bname, sizeof(bname), "%s.b%02u", img_prefix, i);
			const uint8_t *bdata = venice_pil_fw_get(board, bname, &bsz, &bowned);
			if (bdata == NULL || bsz != seg.file_size) {
				venice_pil_fw_put(bdata, bsz, bowned);
				*err_out = "seg_missing";
				ok = false;
				break;
			}
			memcpy((void *)seg_va, bdata, seg.file_size);
			hakios_cache_clean((uintptr_t)seg_va, (uintptr_t)seg_va + seg.file_size);
			hakios_barrier();
			bool match = memcmp((const void *)seg_va, bdata, seg.file_size) == 0;
			venice_pil_fw_put(bdata, bsz, bowned);
			if (!match) {
				*err_out = "seg_verify";
				ok = false;
				break;
			}
			hakios_cache_flush((uintptr_t)seg_va, (uintptr_t)seg_va + seg.file_size);
			hakios_barrier();
		}
		if (seg.memory_size > seg.file_size) {
			uint32_t zlen = seg.memory_size - seg.file_size;
			venice_pil_zero_io(seg_va + seg.file_size, zlen);
			hakios_cache_flush((uintptr_t)(seg_va + seg.file_size),
			    (uintptr_t)(seg_va + seg.memory_size));
			hakios_barrier();
		}
	}
	venice_adsp_unmap(region_map_va, region_map_sz);
	return ok;
}

static bool
venice_pil_prepare_smp2p(uint32_t part_off)
{
	if (part_off == 0u || v_pil.smem_va == 0) {
		return false;
	}
	struct hakios_smem area = venice_pil_smem_area();
	uint32_t cacheline = 0, psize = 0;
	uint32_t found_part = hakios_smem_partition(&area, 0u, 2u, &cacheline, &psize);
	if (found_part == 0u) {
		return false;
	}
	part_off = found_part;

	/* Zero GLINK head/tail marks (item 478) if already allocated so DSP starts clean. */
	struct smem_item gitem;
	if (hakios_smem_items_of(&area, part_off, cacheline, &gitem, 1u, VENICE_ADSP_GLINK_DESC_ITEM) > 0u &&
	    gitem.size >= 16u) {
		for (uint32_t w = 0; w < 4u; w++) {
			venice_pil_smem_wr32(gitem.offset + w * 4u, 0u);
		}
		hakios_barrier();
	}

	uint32_t their_flags = 0u;
	struct smem_item theirs;
	if (hakios_smem_items_of(&area, part_off, cacheline, &theirs, 1u, VENICE_ADSP_SMP2P_THEIRS) > 0u &&
	    theirs.size >= sizeof(struct smp2p)) {
		v_pil.their_smp2p_off = theirs.offset;
		struct smp2p sw;
		if (hakios_smem_peek(&area, theirs.offset, &sw, sizeof(sw)) && sw.magic == SMP2P_MAGIC) {
			their_flags = sw.flags;
		}
	}

	struct smem_item ours;
	if (hakios_smem_items_of(&area, part_off, cacheline, &ours, 1u, VENICE_ADSP_SMP2P_OURS) > 0u &&
	    ours.size >= sizeof(struct smp2p)) {
		v_pil.our_smp2p_off = ours.offset;
		uint32_t flags = (their_flags & SMP2P_RESTART_DONE) ? SMP2P_RESTART_ACK : 0u;
		struct smp2p words;
		bzero(&words, sizeof(words));
		words.magic = SMP2P_MAGIC;
		words.version = SMP2P_VERSION | (SMP2P_RESTART_ACKS << 8);
		words.local = 0u;
		words.remote = 2u;
		words.total = 16u;
		words.valid = 1u;
		words.flags = flags;
		strlcpy(words.entry[0].name, "master-kernel", sizeof(words.entry[0].name));
		words.entry[0].value = 0u;
		for (uint32_t w = 0; w < (uint32_t)(sizeof(words) / 4u); w++) {
			uint32_t val = 0u;
			memcpy(&val, (const uint8_t *)&words + w * 4u, 4u);
			venice_pil_smem_wr32(v_pil.our_smp2p_off + w * 4u, val);
		}
		hakios_barrier();
		return true;
	}

	lck_mtx_lock(&hakios_smem_alloc_lock);
	struct smem_partition prt;
	bool ok = false;
	if (!hakios_smem_peek(&area, part_off, &prt, sizeof(prt)) ||
	    memcmp(prt.magic, "$PRT", 4) != 0 || prt.size != psize ||
	    prt.free_uncached > prt.free_cached) {
		goto out_unlock;
	}
	uint32_t aligned = ((uint32_t)sizeof(struct smp2p) + 7u) & ~7u;
	uint32_t need_bytes = (uint32_t)sizeof(struct smem_entry) + aligned;
	if (prt.free_cached - prt.free_uncached < need_bytes) {
		goto out_unlock;
	}
	struct smem_entry ent;
	bzero(&ent, sizeof(ent));
	ent.canary = SMEM_CANARY;
	ent.item = VENICE_ADSP_SMP2P_OURS;
	ent.size = aligned;
	ent.padding_data = (uint16_t)(aligned - sizeof(struct smp2p));
	uint32_t ent_off = part_off + prt.free_uncached;
	uint32_t pay_off = ent_off + (uint32_t)sizeof(struct smem_entry);

	struct smp2p words;
	bzero(&words, sizeof(words));
	words.magic = SMP2P_MAGIC;
	words.version = SMP2P_VERSION | (SMP2P_RESTART_ACKS << 8);
	words.local = 0u;
	words.remote = 2u;
	words.total = 16u;
	words.valid = 1u;
	words.flags = (their_flags & SMP2P_RESTART_DONE) ? SMP2P_RESTART_ACK : 0u;
	strlcpy(words.entry[0].name, "master-kernel", sizeof(words.entry[0].name));
	words.entry[0].value = 0u;

	for (uint32_t w = 0; w < (uint32_t)(sizeof(ent) / 4u); w++) {
		uint32_t val = 0u;
		memcpy(&val, (const uint8_t *)&ent + w * 4u, 4u);
		venice_pil_smem_wr32(ent_off + w * 4u, val);
	}
	for (uint32_t w = 0; w < (uint32_t)(sizeof(words) / 4u); w++) {
		uint32_t val = 0u;
		memcpy(&val, (const uint8_t *)&words + w * 4u, 4u);
		venice_pil_smem_wr32(pay_off + w * 4u, val);
	}
	hakios_barrier();
	venice_pil_smem_wr32(part_off + 12u, prt.free_uncached + need_bytes);
	hakios_barrier();
	v_pil.our_smp2p_off = pay_off;
	ok = true;

out_unlock:
	lck_mtx_unlock(&hakios_smem_alloc_lock);
	return ok;
}

static bool
venice_pil_read_theirs(struct smp2p *out)
{
	struct hakios_smem area = venice_pil_smem_area();
	if (v_pil.their_smp2p_off == 0u) {
		uint32_t cl = 0, psz = 0;
		uint32_t part = hakios_smem_partition(&area, 0u, 2u, &cl, &psz);
		struct smem_item it;
		if (part != 0u && hakios_smem_items_of(&area, part, cl, &it, 1u, VENICE_ADSP_SMP2P_THEIRS) > 0u &&
		    it.size >= sizeof(*out)) {
			v_pil.their_smp2p_off = it.offset;
		}
	}
	if (v_pil.their_smp2p_off == 0u) {
		return false;
	}
	return hakios_smem_peek(&area, v_pil.their_smp2p_off, out, sizeof(*out)) &&
	       out->magic == SMP2P_MAGIC;
}

static uint32_t
venice_pil_slave_state(const struct smp2p *words)
{
	int idx = smp2p_entry(words, "slave-kernel");
	return idx < 0 ? 0u : words->entry[idx].value;
}

static void
venice_pil_negotiate_smp2p(const struct smp2p *theirs, bool *negotiated_io)
{
	if (negotiated_io == NULL || *negotiated_io || v_pil.our_smp2p_off == 0u) {
		return;
	}
	uint32_t our_ver = venice_pil_smem_rd32(v_pil.our_smp2p_off + SMP2P_AT_VERSION);
	if ((theirs->version & 0xffu) != (our_ver & 0xffu)) {
		return;
	}
	uint32_t feat = (our_ver >> 8) & (theirs->version >> 8);
	if (feat != (our_ver >> 8)) {
		venice_pil_smem_wr32(v_pil.our_smp2p_off + SMP2P_AT_VERSION,
		    (feat << 8) | (our_ver & 0xffu));
	}
	hakios_barrier();
	/* Ring outbound SMP2P once on initial agreement so ADSP wakes & binds master-kernel stop bit. */
	venice_pil_ring_smp2p();
	*negotiated_io = true;
}

static void
venice_pil_ack_restart(const struct smp2p *theirs)
{
	if (v_pil.our_smp2p_off == 0u) {
		return;
	}
	uint32_t our_flags = venice_pil_smem_rd32(v_pil.our_smp2p_off + SMP2P_AT_FLAGS);
	uint32_t want = (theirs->flags & SMP2P_RESTART_DONE) ? SMP2P_RESTART_ACK : 0u;
	if ((our_flags & SMP2P_RESTART_ACK) != want) {
		our_flags = (our_flags & ~SMP2P_RESTART_ACK) | want;
		venice_pil_smem_wr32(v_pil.our_smp2p_off + SMP2P_AT_FLAGS, our_flags);
		hakios_barrier();
		venice_pil_ring_smp2p();
	}
}

static bool
venice_pil_quiesce_ipcc(bool eff_irq_safe, uint32_t *db_clr_out, uint32_t *db_rem_out)
{
	venice_adsp_ipcc_irq_quiesce(eff_irq_safe);
	*db_clr_out = 0u;
	*db_rem_out = 1u;
	if (v_pil.ipcc_va == 0) {
		return false;
	}
	/* Mask both LPASS doorbell signals (SMP2P sig 2, GLINK sig 0) on the mapped IPCC block. */
	wr(v_pil.ipcc_va + IPCC_DISABLE, (IPCC_LPASS << 16) | IPCC_SMP2P);
	wr(v_pil.ipcc_va + IPCC_DISABLE, (IPCC_LPASS << 16) | IPCC_GLINK);
	hakios_barrier();

	/* Drain any already-latched LPASS doorbells; leave other IPCC clients untouched. */
	uint32_t clr = 0u;
	for (uint32_t i = 0u; i < 16u; i++) {
		uint32_t who = rd(v_pil.ipcc_va + IPCC_RECEIVED);
		if (who == IPCC_NOBODY || (who >> 16) != IPCC_LPASS) {
			break;
		}
		wr(v_pil.ipcc_va + IPCC_CLEAR, who);
		hakios_barrier();
		clr++;
	}
	uint32_t rem_who = rd(v_pil.ipcc_va + IPCC_RECEIVED);
	bool db_quiet = (rem_who == IPCC_NOBODY || (rem_who >> 16) != IPCC_LPASS);
	*db_clr_out = clr;
	*db_rem_out = db_quiet ? 0u : 1u;
	return db_quiet;
}

static void
venice_adsp_pil_teardown(bool irq_safe)
{
	if (!v_pil.active) {
		return;
	}
	bool eff_irq_safe = irq_safe || !ml_get_interrupts_enabled();
	uint32_t stop_ack = 0u;
	int pas1_shut = -1, pas36_shut = -1;
	bool qmp_off_ok = false, rails_off_ok = false;

	if (v_pil.pas1_up) {
		if (!v_pil.fatal && v_pil.our_smp2p_off != 0u && v_pil.smem_va != 0) {
			struct hakios_smem area = venice_pil_smem_area();
			struct smp2p our_hdr;
			int m_idx = 0;
			if (hakios_smem_peek(&area, v_pil.our_smp2p_off, &our_hdr, sizeof(our_hdr)) &&
			    our_hdr.magic == SMP2P_MAGIC) {
				int found_idx = smp2p_entry(&our_hdr, "master-kernel");
				if (found_idx >= 0) {
					m_idx = found_idx;
				}
			}
			uint32_t val_off = v_pil.our_smp2p_off + SMP2P_AT_VALUE((uint32_t)m_idx);
			venice_pil_smem_wr32(val_off, VENICE_PIL_DSP_STOP);
			hakios_barrier();
			venice_pil_ring_smp2p();
			uint32_t wait_ms = eff_irq_safe ? VENICE_ADSP_STOP_WAIT_IRQ_MS : VENICE_ADSP_STOP_WAIT_MS;
			for (uint32_t ms = 0; ms < wait_ms; ms++) {
				struct smp2p sw;
				if (venice_pil_read_theirs(&sw)) {
					uint32_t st = venice_pil_slave_state(&sw);
					if ((st & (VENICE_PIL_DSP_STOP_ACK | VENICE_PIL_DSP_SHUTDOWN_ACK)) != 0u) {
						stop_ack = 1u;
						break;
					}
					if ((st & VENICE_PIL_DSP_FATAL) != 0u) {
						v_pil.fatal = true;
						break;
					}
				}
				venice_pil_sleep_ms(1u, eff_irq_safe);
			}
			venice_pil_smem_wr32(val_off, 0u);
			hakios_barrier();
			venice_pil_ring_smp2p();
		}
	}
	if (v_pil.pas1_up || v_pil.pas1_inited) {
		uint64_t ans = 0;
		pas1_shut = hakios_scm_call(SCM_64 | SCM_SIP | SCM_PAS_SHUTDOWN, SCM_ONE_VALUE,
		    VENICE_ADSP_PAS_ID, 0u, 0u, &ans);
		if (pas1_shut == 0 && ans != 0u) {
			pas1_shut = (int)ans;
		}
		v_pil.pas1_up = false;
		if (pas1_shut == 0) {
			v_pil.pas1_inited = false;
		}
	}
	if (v_pil.pas36_up || v_pil.pas36_inited) {
		uint64_t ans = 0;
		pas36_shut = hakios_scm_call(SCM_64 | SCM_SIP | SCM_PAS_SHUTDOWN, SCM_ONE_VALUE,
		    VENICE_ADSP_DTB_PAS_ID, 0u, 0u, &ans);
		if (pas36_shut == 0 && ans != 0u) {
			pas36_shut = (int)ans;
		}
		v_pil.pas36_up = false;
		if (pas36_shut == 0) {
			v_pil.pas36_inited = false;
		}
	}
	if (v_pil.qmp_on) {
		qmp_off_ok = venice_pil_qmp_send("{class: image, res: load_state, name: adsp, val: off}", eff_irq_safe);
		v_pil.qmp_on = false;
	}
	if (v_pil.bw_held) {
		venice_pil_vote_bw(false, eff_irq_safe);
	}
	if (v_pil.rails_held) {
		rails_off_ok = venice_pil_rails(0u, eff_irq_safe);
		if (rails_off_ok) {
			v_pil.rails_dropped = true;
		}
		v_pil.rails_held = false;
	} else if (v_pil.rails_dropped) {
		rails_off_ok = true;
	}
	bool ipcc_dis = (v_pil.ipcc_va != 0);
	uint32_t db_clr = 0u, db_rem = 1u;
	bool db_quiet = venice_pil_quiesce_ipcc(eff_irq_safe, &db_clr, &db_rem);
	bool ipcc_irq_quiet = !__atomic_load_n(&v_adsp_irq.attached, __ATOMIC_ACQUIRE) ||
	    (eff_irq_safe && __atomic_load_n(&v_adsp_irq.masked, __ATOMIC_ACQUIRE) != 0u);
	bool pas1_ok = (pas1_shut == 0) || (!v_pil.attached && pas1_shut == -1);
	bool pas36_ok = (pas36_shut == 0) || (!v_pil.attached && pas36_shut == -1);
	bool glink_quiet = (__atomic_load_n(&v_adsp.glink_active, __ATOMIC_ACQUIRE) == 0u) &&
	    !glink.up && (eff_irq_safe || !link_runs);
	bool lpi_quiet = !v_audible.active && !v_audible.lpi_saved;
	bool hw_irq_safe = ipcc_dis && db_quiet && (db_rem == 0u) && ipcc_irq_quiet &&
	    pas1_ok && pas36_ok && glink_quiet && lpi_quiet;
	if (!eff_irq_safe) {
		venice_pil_free_hdr_pages();
		venice_pil_unmap_all();
	}
	v_pil.active = false;
	/* Worst-case line <= 146 B (even at INT32_MIN p1/p36, mode=graceful, db=16/1, UINT64_MAX cnt). */
	tell("VENICE-ADSP-SHUT: irq_safe=%u ack=%u p1=%d p36=%d q=%u r=%u/%u mode=%s ip=%u db=%u/%u irq4406=%u irq4406_cnt=%llu\n",
	    hw_irq_safe ? 1u : 0u, stop_ack, pas1_shut, pas36_shut,
	    qmp_off_ok ? 1u : 0u, rails_off_ok ? 1u : 0u, v_pil.rails_held ? 1u : 0u,
	    eff_irq_safe ? "quiesce" : "graceful",
	    ipcc_dis ? 1u : 0u, db_clr, db_rem,
	    __atomic_load_n(&v_adsp_irq.attached, __ATOMIC_ACQUIRE) ? 1u : 0u,
	    (unsigned long long)__atomic_load_n(&v_adsp_irq.irq_count, __ATOMIC_RELAXED));
}

static void
venice_adsp_pil_test_reset(void)
{
	v_pil.pas1_inited = false;
	v_pil.pas36_inited = false;
	venice_pil_free_hdr_pages();
	venice_pil_unmap_all();
	bzero(&v_pil, sizeof(v_pil));
}

static void
venice_adsp_pil_stop_defer(bool irq_safe)
{
	__atomic_store_n(&v_pil_defer.stop, 1u, __ATOMIC_RELEASE);
	if (irq_safe || !ml_get_interrupts_enabled()) {
		return;
	}
	for (uint32_t i = 0; i < 200u && __atomic_load_n(&v_pil_defer.running, __ATOMIC_ACQUIRE) != 0u; i++) {
		venice_pil_sleep_ms(10u, false);
	}
}

static void
venice_adsp_defer_thread(__unused void *param, __unused wait_result_t result)
{
	uint32_t elapsed = 0u;
	bool found = false;
	bool stopped = false;

	while (elapsed < v_pil_defer.wait_ms) {
		if (__atomic_load_n(&v_pil_defer.stop, __ATOMIC_ACQUIRE) != 0u) {
			stopped = true;
			break;
		}
		if (venice_adsp_probe_fw_size(v_pil_defer.board, "adsp_dtb.mdt", NULL) != 0u &&
		    venice_adsp_probe_fw_size(v_pil_defer.board, "adsp.mdt", NULL) != 0u) {
			found = true;
			break;
		}
		venice_pil_sleep_ms(VENICE_ADSP_DEFER_POLL_MS, false);
		elapsed += VENICE_ADSP_DEFER_POLL_MS;
	}
	if (!stopped && __atomic_load_n(&v_pil_defer.stop, __ATOMIC_ACQUIRE) != 0u) {
		stopped = true;
	}
	if (stopped) {
		tell("VENICE-ADSP: defer=stopped elapsed_ms=%u\n", elapsed);
	} else {
		tell("VENICE-ADSP: defer=ready fw=%u elapsed_ms=%u\n", found ? 1u : 0u, elapsed);
		venice_adsp_probe_inner(v_pil_defer.board, v_pil_defer.default_keep ? 4u : 3u, false);
	}
	__atomic_store_n(&v_pil_defer.running, 0u, __ATOMIC_RELEASE);
	thread_terminate(current_thread());
}

static void
venice_adsp_schedule_defer(const struct hakios_board *board, uint32_t wait_ms, bool default_keep)
{
	thread_t thr = NULL;
	if (__atomic_exchange_n(&v_pil_defer.running, 1u, __ATOMIC_ACQ_REL) != 0u) {
		return;
	}
	__atomic_store_n(&v_pil_defer.stop, 0u, __ATOMIC_RELEASE);
	v_pil_defer.board = board;
	v_pil_defer.wait_ms = wait_ms;
	v_pil_defer.default_keep = default_keep;
	if (kernel_thread_start(venice_adsp_defer_thread, NULL, &thr) != KERN_SUCCESS) {
		__atomic_store_n(&v_pil_defer.running, 0u, __ATOMIC_RELEASE);
		tell("VENICE-ADSP: defer=thread_fail ms=%u\n", wait_ms);
		return;
	}
	thread_deallocate(thr);
	tell("VENICE-ADSP: defer=wait ms=%u\n", wait_ms);
}

static void
venice_pil_append_str(char *dst, size_t cap, size_t *pos, const char *s)
{
	if (dst == NULL || pos == NULL || s == NULL || *pos + 1u >= cap) {
		return;
	}
	while (*s != '\0' && *pos + 1u < cap) {
		dst[*pos] = *s;
		(*pos)++;
		s++;
	}
	dst[*pos] = '\0';
}

static void
venice_pil_append_u32(char *dst, size_t cap, size_t *pos, uint32_t v, bool hex)
{
	char tmp[16];
	unsigned n = 0;

	if (hex) {
		venice_pil_append_str(dst, cap, pos, "0x");
		if (v == 0u) {
			venice_pil_append_str(dst, cap, pos, "0");
			return;
		}
		while (v != 0u && n < sizeof(tmp)) {
			uint32_t d = v & 0xfu;
			tmp[n++] = (char)(d < 10u ? ('0' + d) : ('a' + (d - 10u)));
			v >>= 4u;
		}
	} else {
		if (v == 0u) {
			venice_pil_append_str(dst, cap, pos, "0");
			return;
		}
		while (v != 0u && n < sizeof(tmp)) {
			tmp[n++] = (char)('0' + (v % 10u));
			v /= 10u;
		}
	}
	while (n > 0u && *pos + 1u < cap) {
		dst[*pos] = tmp[--n];
		(*pos)++;
	}
	if (*pos < cap) {
		dst[*pos] = '\0';
	}
}

static __attribute__((noinline, minsize)) void
venice_pil_dump_post(uint32_t part_off, uint32_t cacheline)
{
	struct hakios_smem area = venice_pil_smem_area();
	uint32_t cl = cacheline;
	uint32_t psz = 0u;
	uint32_t part = part_off;
	if (part == 0u || cl == 0u) {
		part = hakios_smem_partition(&area, 0u, 2u, &cl, &psz);
	}

	struct smem_partition prt;
	bzero(&prt, sizeof(prt));
	if (part != 0u) {
		(void)hakios_smem_peek(&area, part, &prt, sizeof(prt));
	}

	struct smem_item items[12];
	bzero(items, sizeof(items));
	unsigned n_items = (part != 0u) ? hakios_smem_items(&area, part, cl, items, 12u) : 0u;

	char items_buf[112];
	size_t ipos = 0u;
	items_buf[0] = '\0';
	if (n_items == 0u) {
		venice_pil_append_str(items_buf, sizeof(items_buf), &ipos, "none");
	} else {
		unsigned lim = n_items < 8u ? n_items : 8u;
		for (unsigned i = 0u; i < lim; i++) {
			if (i > 0u) {
				venice_pil_append_str(items_buf, sizeof(items_buf), &ipos, ",");
			}
			venice_pil_append_u32(items_buf, sizeof(items_buf), &ipos, items[i].item, false);
			venice_pil_append_str(items_buf, sizeof(items_buf), &ipos, ":");
			venice_pil_append_u32(items_buf, sizeof(items_buf), &ipos, items[i].size, false);
		}
		if (n_items > lim) {
			venice_pil_append_str(items_buf, sizeof(items_buf), &ipos, ",+");
		}
	}

	uint32_t our_flags = 0u, our_e0 = 0u;
	if (v_pil.our_smp2p_off != 0u) {
		our_flags = venice_pil_smem_rd32(v_pil.our_smp2p_off + SMP2P_AT_FLAGS);
		our_e0 = venice_pil_smem_rd32(v_pil.our_smp2p_off + SMP2P_AT_VALUE(0));
	}

	struct smp2p sw;
	bzero(&sw, sizeof(sw));
	uint32_t their_off = v_pil.their_smp2p_off;
	if (their_off == 0u && part != 0u) {
		struct smem_item ti;
		if (hakios_smem_items_of(&area, part, cl, &ti, 1u, VENICE_ADSP_SMP2P_THEIRS) > 0u &&
		    ti.size >= sizeof(sw)) {
			their_off = ti.offset;
		}
	}
	if (their_off == 0u) {
		uint32_t tsz = 0u;
		uint32_t goff = hakios_smem_item(&area, 0u, 2u, VENICE_ADSP_SMP2P_THEIRS, &tsz);
		if (goff != 0u && tsz >= sizeof(sw)) {
			their_off = goff;
		}
	}
	if (their_off != 0u) {
		(void)hakios_smem_peek(&area, their_off, &sw, sizeof(sw));
	}

	char ent_buf[72];
	size_t epos = 0u;
	ent_buf[0] = '\0';
	if (sw.magic == SMP2P_MAGIC && sw.valid > 0u) {
		uint32_t lim = sw.valid < 2u ? sw.valid : 2u;
		for (uint32_t i = 0u; i < lim; i++) {
			char ename[17];
			memcpy(ename, sw.entry[i].name, 16u);
			ename[16] = '\0';
			for (size_t k = 0u; ename[k] != '\0'; k++) {
				if ((unsigned char)ename[k] < 0x20u || (unsigned char)ename[k] > 0x7eu) {
					ename[k] = '.';
				}
			}
			if (i > 0u) {
				venice_pil_append_str(ent_buf, sizeof(ent_buf), &epos, ",");
			}
			venice_pil_append_str(ent_buf, sizeof(ent_buf), &epos, "e");
			venice_pil_append_u32(ent_buf, sizeof(ent_buf), &epos, i, false);
			venice_pil_append_str(ent_buf, sizeof(ent_buf), &epos, "=");
			venice_pil_append_str(ent_buf, sizeof(ent_buf), &epos, ename);
			venice_pil_append_str(ent_buf, sizeof(ent_buf), &epos, ":");
			venice_pil_append_u32(ent_buf, sizeof(ent_buf), &epos, sw.entry[i].value, true);
		}
	} else {
		venice_pil_append_str(ent_buf, sizeof(ent_buf), &epos, "e=none");
	}

	uint32_t crash_off = 0u, crash_sz = 0u;
	if (part != 0u) {
		struct smem_item ci;
		if (hakios_smem_items_of(&area, part, cl, &ci, 1u, VENICE_ADSP_SMP2P_CRASH) > 0u) {
			crash_off = ci.offset;
			crash_sz = ci.size;
		}
	}
	if (crash_off == 0u) {
		crash_off = hakios_smem_item(&area, 0u, 2u, VENICE_ADSP_SMP2P_CRASH, &crash_sz);
	}
	char crash_buf[76];
	crash_buf[0] = '\0';
	if (crash_off != 0u && crash_sz > 0u) {
		uint32_t take = crash_sz < (uint32_t)(sizeof(crash_buf) - 1u)
		    ? crash_sz
		    : (uint32_t)(sizeof(crash_buf) - 1u);
		if (hakios_smem_peek(&area, crash_off, crash_buf, take)) {
			crash_buf[take] = '\0';
			for (uint32_t k = 0u; k < take; k++) {
				unsigned char ch = (unsigned char)crash_buf[k];
				if (ch == 0u) {
					break;
				}
				if (ch < 0x20u || ch > 0x7eu || ch == '"') {
					crash_buf[k] = '.';
				}
			}
		}
	}
	if (crash_buf[0] == '\0') {
		strlcpy(crash_buf, "none", sizeof(crash_buf));
	}

	tell("VENICE-ADSP-POST: part=0x%x free=(0x%x,0x%x) n=%u items=%s\n",
	    part, prt.free_uncached, prt.free_cached, n_items, items_buf);
	tell("VENICE-ADSP-POST2: our=(0x%x,fl=0x%x,e0=0x%x) their=(0x%x,m=0x%x,v=0x%x,lr=%u:%u,cnt=%u/%u,fl=0x%x,%s) crash423=(%u,\"%s\")\n",
	    v_pil.our_smp2p_off, our_flags, our_e0,
	    their_off, sw.magic, sw.version, (unsigned)sw.local, (unsigned)sw.remote,
	    (unsigned)sw.valid, (unsigned)sw.total, sw.flags, ent_buf,
	    crash_sz, crash_buf);
}

static __attribute__((noinline, minsize)) void
venice_adsp_pil_probe(const struct hakios_board *board, struct hakios_smem *sm, struct smem_table *toc,
    bool toc_ok, uint32_t part_off, uint32_t cacheline, bool smp_in_ok, uint32_t smp_in_state, bool default_keep)
{
	(void)toc_ok;
	(void)toc;
	venice_adsp_pil_test_reset();
	v_pil.active = true;
	v_pil.fw_src = "none";

	uint32_t wait_ms = VENICE_ADSP_PIL_WAIT_MS_DEF;
	uint32_t keep_up = default_keep ? 1u : 0u;
	uint32_t again = 0u;
	uint32_t pil_step = 7u;
	uint32_t trace_ms = 0u;
	uint32_t nowait = 0u;
	uint32_t force_mem_setup = 0u;
	uint32_t pil_wimg = VM_WIMG_COPYBACK;
	PE_parse_boot_argn("adsp_wait_ms", &wait_ms, sizeof(wait_ms));
	if (wait_ms < 10u) {
		wait_ms = 10u;
	} else if (wait_ms > VENICE_ADSP_PIL_WAIT_MS_MAX) {
		wait_ms = VENICE_ADSP_PIL_WAIT_MS_MAX;
	}
	PE_parse_boot_argn("adsp_keep", &keep_up, sizeof(keep_up));
	PE_parse_boot_argn("adsp_again", &again, sizeof(again));
	PE_parse_boot_argn("adsp_pil_step", &pil_step, sizeof(pil_step));
	if (pil_step < 1u) {
		pil_step = 1u;
	} else if (pil_step > 7u) {
		pil_step = 7u;
	}
	PE_parse_boot_argn("adsp_trace_ms", &trace_ms, sizeof(trace_ms));
	if (trace_ms > 5000u) {
		trace_ms = 5000u;
	}
	PE_parse_boot_argn("adsp_pil_nowait", &nowait, sizeof(nowait));
	if (nowait != 0u) {
		wait_ms = 0u;
	}
	PE_parse_boot_argn("adsp_pil_mem_setup", &force_mem_setup, sizeof(force_mem_setup));
	PE_parse_boot_argn("adsp_pil_wimg", &pil_wimg, sizeof(pil_wimg));
	if (pil_wimg != VM_WIMG_COPYBACK && pil_wimg != VM_WIMG_WCOMB && pil_wimg != VM_WIMG_IO) {
		pil_wimg = VM_WIMG_COPYBACK;
	}

	uint64_t ans = 0;
	const char *err = "none";
	int scm_rc = 0;
	struct venice_pil_image_plan dtb_plan, adsp_plan;
	bzero(&dtb_plan, sizeof(dtb_plan));
	bzero(&adsp_plan, sizeof(adsp_plan));

	bool already_live = smp_in_ok && (smp_in_state & VENICE_PIL_DSP_READY) != 0u &&
	    (smp_in_state & VENICE_PIL_DSP_STOP_ACK) == 0u &&
	    (smp_in_state & VENICE_PIL_DSP_FATAL) == 0u;

	if (already_live && again == 0u) {
		uint32_t gmarks[4] = { 0, 0, 0, 0 };
		uint32_t glink_ok = 0u;
		v_pil.attached = true;
		v_pil.ready = true;
		v_pil.handover = (smp_in_state & VENICE_PIL_DSP_HANDOVER) != 0u;
		v_pil.fatal = false;
		v_pil.fw_src = "prebooted";

		venice_adsp_smem_discover(sm, toc, toc_ok, part_off, cacheline);
		if (part_off != 0u) {
			struct smem_item gi[3];
			if (hakios_smem_items_of(sm, part_off, cacheline, gi, 1u, VENICE_ADSP_GLINK_DESC_ITEM) > 0u &&
			    gi[0].size >= 16u) {
				(void)hakios_smem_peek(sm, gi[0].offset, gmarks, sizeof(gmarks));
				glink_ok = 1u;
			}
		}
		if (keep_up != 0u) {
			(void)venice_adsp_attach_qrtr(board, v_adsp.smem_va, v_adsp.ipcc_va,
			    true, gmarks, glink_ok != 0u);
		} else {
			venice_adsp_glink_probe_ex(gmarks[0], gmarks[1], gmarks[2], gmarks[3],
			    true, smp_in_state, glink_ok != 0u, true);
		}
		tell("VENICE-ADSP-BOOT: pas36=0 pas1=0 dtb_segs=0 adsp_segs=0(bss=0) "
		    "ready=1 handover=%u fatal=%u state=0x%x wait_ms=0 rails_drop=1 glink=%u keep=%u err=none(0) attached=1 fw_src=%s\n",
		    v_pil.handover ? 1u : 0u, v_pil.fatal ? 1u : 0u, smp_in_state,
		    glink_ok, keep_up, v_pil.fw_src);
		if (keep_up != 0u) {
			return;
		}
		venice_adsp_teardown(false);
		venice_adsp_pil_teardown(false);
		return;
	}

	/* Verify TZ PAS availability & support for PAS 1 and PAS 36 before mutating state. */
	if (hakios_scm_call(SCM_64 | SCM_SIP | SCM_PAS_IS_SUPPORTED, SCM_ONE_VALUE,
	    VENICE_ADSP_PAS_ID, 0u, 0u, &ans) != 0 || ans == 0u ||
	    hakios_scm_call(SCM_64 | SCM_SIP | SCM_PAS_IS_SUPPORTED, SCM_ONE_VALUE,
	    VENICE_ADSP_DTB_PAS_ID, 0u, 0u, &ans) != 0 || ans == 0u) {
		err = "pas_unsupported";
		goto out_fail;
	}

	uint64_t adsp_pa = (board != NULL && board->adsp.memory != 0u) ? board->adsp.memory : VENICE_ADSP_MEM_PHYS;
	uint32_t adsp_sz = (board != NULL && board->adsp.memory_size != 0u) ? board->adsp.memory_size : VENICE_ADSP_MEM_SIZE;
	if (!venice_pil_plan_image(board, VENICE_ADSP_DTB_PAS_ID, "adsp_dtb.mdt",
	    VENICE_ADSP_DTB_PHYS, VENICE_ADSP_DTB_SIZE, &dtb_plan, &err) ||
	    !venice_pil_plan_image(board, VENICE_ADSP_PAS_ID, "adsp.mdt",
	    adsp_pa, adsp_sz, &adsp_plan, &err)) {
		goto out_fail;
	}

	/* Map AOSS QMP, IPCC, SMEM, cmd-db, and RPMh APPS RSC (all 16 KiB-aligned). */
	uint64_t aoss_pa = (board != NULL && board->ipc.aoss != 0u) ? board->ipc.aoss : VENICE_AOSS_QMP_PHYS;
	uint64_t ipcc_pa = (board != NULL && board->ipc.ipcc != 0u) ? board->ipc.ipcc : VENICE_IPCC_PHYS;
	uint64_t smem_pa = (board != NULL && board->ipc.smem != 0u) ? board->ipc.smem : VENICE_SMEM_PHYS;
	uint32_t smem_sz = (board != NULL && board->ipc.smem_size != 0u) ? board->ipc.smem_size : VENICE_SMEM_SIZE;
	uint64_t cdb_pa = (board != NULL && board->rpmh.cmd_db != 0u) ? board->rpmh.cmd_db : VENICE_CMD_DB_PHYS;
	uint32_t cdb_sz = (board != NULL && board->rpmh.cmd_db_size != 0u) ? board->rpmh.cmd_db_size : VENICE_CMD_DB_SIZE;
	uint64_t rsc_pa = (board != NULL && board->rpmh.rsc != 0u) ? board->rpmh.rsc : VENICE_RPMH_RSC_PHYS;
	v_pil.rsc_tcs_off = (board != NULL && board->rpmh.tcs_offset != 0u) ? board->rpmh.tcs_offset : VENICE_RPMH_TCS_OFFSET;
	v_pil.cmd_db_sz = cdb_sz;
	v_pil.smem_sz = smem_sz;

	v_pil.aoss_va = venice_adsp_map_unmappable(aoss_pa, VENICE_AOSS_QMP_SIZE, VM_WIMG_IO,
	    &v_pil.aoss_map_va, &v_pil.aoss_map_sz);
	v_pil.ipcc_va = venice_adsp_map_unmappable(ipcc_pa, VENICE_IPCC_SIZE, VM_WIMG_IO,
	    &v_pil.ipcc_map_va, &v_pil.ipcc_map_sz);
	v_pil.smem_va = venice_adsp_map_unmappable(smem_pa, smem_sz, VM_WIMG_WCOMB,
	    &v_pil.smem_map_va, &v_pil.smem_map_sz);
	v_pil.cmd_db_va = venice_adsp_map_unmappable(cdb_pa, cdb_sz, VM_WIMG_WCOMB,
	    &v_pil.cmd_db_map_va, &v_pil.cmd_db_map_sz);
	v_pil.rsc_va = venice_adsp_map_unmappable(rsc_pa, VENICE_RPMH_RSC_SIZE, VM_WIMG_IO,
	    &v_pil.rsc_map_va, &v_pil.rsc_map_sz);

	if (v_pil.aoss_va == 0 || v_pil.ipcc_va == 0 || v_pil.smem_va == 0 ||
	    v_pil.cmd_db_va == 0 || v_pil.rsc_va == 0) {
		err = "mmio_map";
		goto out_fail;
	}

	/* If adsp_again=1 requested a cold restart of an already-live DSP, shut it down cleanly first. */
	if (already_live) {
		(void)venice_pil_prepare_smp2p(part_off);
		if (v_pil.our_smp2p_off != 0u) {
			venice_pil_smem_wr32(v_pil.our_smp2p_off + SMP2P_AT_VALUE(0), VENICE_PIL_DSP_STOP);
			hakios_barrier();
			venice_pil_ring_smp2p();
			for (uint32_t ms = 0; ms < VENICE_ADSP_STOP_WAIT_MS; ms++) {
				struct smp2p sw;
				if (venice_pil_read_theirs(&sw) &&
				    (venice_pil_slave_state(&sw) & (VENICE_PIL_DSP_STOP_ACK | VENICE_PIL_DSP_SHUTDOWN_ACK)) != 0u) {
					break;
				}
				venice_pil_sleep_ms(1u, false);
			}
			venice_pil_smem_wr32(v_pil.our_smp2p_off + SMP2P_AT_VALUE(0), 0u);
			hakios_barrier();
		}
		(void)hakios_scm_call(SCM_64 | SCM_SIP | SCM_PAS_SHUTDOWN, SCM_ONE_VALUE,
		    VENICE_ADSP_PAS_ID, 0u, 0u, &ans);
		(void)hakios_scm_call(SCM_64 | SCM_SIP | SCM_PAS_SHUTDOWN, SCM_ONE_VALUE,
		    VENICE_ADSP_DTB_PAS_ID, 0u, 0u, &ans);
	}

	/* Step 1 complete: Plan images + MMIO mappings ready. */
	tell("VENICE-ADSP-PIL: step=1 plan ok=1 dtb=(segs=%u,span=0x%x,reloc=%u) adsp=(segs=%u,bss=%u,span=0x%x,reloc=%u) live=%u\n",
	    dtb_plan.load_count, dtb_plan.span_4k, dtb_plan.relocatable ? 1u : 0u,
	    adsp_plan.load_count, adsp_plan.bss_count, adsp_plan.span_4k,
	    adsp_plan.relocatable ? 1u : 0u, already_live ? 1u : 0u);
	venice_pil_trace_pause(trace_ms);
	if (pil_step <= 1u) {
		err = "bisect_step1";
		goto out_fail;
	}

	/* Step 2: ADSP DTB (PAS 36) INIT_IMAGE (+ MEM_SETUP only if relocatable or forced). */
	uint64_t hdr_pa = 0u, init_ans = 0u, mem_ans = 0u;
	int init_rc = 0, mem_rc = 1;
	tell("VENICE-ADSP-PIL: step=2 dtb_init start pas=36 reloc=%u\n",
	    (dtb_plan.relocatable || force_mem_setup != 0u) ? 1u : 0u);
	venice_pil_trace_pause(trace_ms);
	if (!venice_pil_init_and_mem_setup(&dtb_plan, &v_pil.pas36_inited, &v_pil.dtb_hdr_page,
	    force_mem_setup != 0u, &hdr_pa, &init_rc, &init_ans, &mem_rc, &mem_ans, &err, &scm_rc)) {
		tell("VENICE-ADSP-PIL: step=2 dtb_init ok=0 pa=0x%llx rc=%d ans=0x%llx mem_rc=%d mem_ans=0x%llx\n",
		    (unsigned long long)hdr_pa, init_rc, (unsigned long long)init_ans, mem_rc, (unsigned long long)mem_ans);
		goto out_fail;
	}
	tell("VENICE-ADSP-PIL: step=2 dtb_init ok=1 pa=0x%llx rc=%d ans=0x%llx mem_rc=%d mem_ans=0x%llx\n",
	    (unsigned long long)hdr_pa, init_rc, (unsigned long long)init_ans, mem_rc, (unsigned long long)mem_ans);
	venice_pil_trace_pause(trace_ms);
	if (pil_step <= 2u) {
		err = "bisect_step2";
		goto out_fail;
	}

	/* Step 3: ADSP DTB (PAS 36) segment copy + verify. */
	tell("VENICE-ADSP-PIL: step=3 dtb_copy start span=0x%x wimg=0x%x\n", dtb_plan.span_4k, pil_wimg);
	venice_pil_trace_pause(trace_ms);
	if (!venice_pil_copy_segments(board, &dtb_plan, "adsp_dtb", pil_wimg, &err)) {
		tell("VENICE-ADSP-PIL: step=3 dtb_copy ok=0 err=%s\n", err);
		goto out_fail;
	}
	tell("VENICE-ADSP-PIL: step=3 dtb_copy ok=1 segs=%u\n", dtb_plan.load_count);
	venice_pil_trace_pause(trace_ms);
	if (pil_step <= 3u) {
		err = "bisect_step3";
		goto out_fail;
	}

	/* Step 4: Vote AOSS QMP, XO clock, RPMh rails, and LPASS DDR BW, then authenticate/reset PAS ID 36. */
	tell("VENICE-ADSP-PIL: step=4 qmp_rails_auth_dtb start\n");
	venice_pil_trace_pause(trace_ms);
	if (!venice_pil_qmp_send("{class: image, res: load_state, name: adsp, val: on}", false)) {
		tell("VENICE-ADSP-PIL: step=4 qmp=0 rails=0 auth_dtb=-1 ans=0x0\n");
		err = "qmp_on";
		goto out_fail;
	}
	v_pil.qmp_on = true;

	venice_pil_vote_xo(false);

	if (!venice_pil_rails(VENICE_ADSP_RAIL_LEVEL, false)) {
		tell("VENICE-ADSP-PIL: step=4 qmp=1 rails=0 auth_dtb=-1 ans=0x0\n");
		err = "rails_on";
		goto out_fail;
	}
	v_pil.rails_held = true;

	venice_pil_vote_bw(true, false);

	ans = 0u;
	scm_rc = hakios_scm_call(SCM_64 | SCM_SIP | SCM_PAS_AUTH_AND_RESET, SCM_ONE_VALUE,
	    VENICE_ADSP_DTB_PAS_ID, 0u, 0u, &ans);
	tell("VENICE-ADSP-PIL: step=4 qmp=1 rails=1 lcx=0x%x@%u lmx=0x%x@%u xo=0x%x(%u) lp0=0x%x(%d) auth_dtb rc=%d ans=0x%llx\n",
	    v_pil.rail_addr[0], v_pil.rail_hlvl[0],
	    v_pil.rail_addr[1], v_pil.rail_hlvl[1],
	    v_pil.xo_addr, v_pil.xo_rc,
	    v_pil.lp0_addr, v_pil.lp0_rc,
	    scm_rc, (unsigned long long)ans);
	venice_pil_trace_pause(trace_ms);
	if (scm_rc != 0 || ans != 0u) {
		if (scm_rc == 0) scm_rc = (int)ans;
		err = "auth_dtb";
		goto out_fail;
	}
	v_pil.pas36_up = true;
	if (pil_step <= 4u) {
		err = "bisect_step4";
		goto out_fail;
	}

	/* Step 5: ADSP firmware (PAS 1) INIT_IMAGE + MEM_SETUP. */
	hdr_pa = 0u;
	init_ans = 0u;
	mem_ans = 0u;
	init_rc = 0;
	mem_rc = 1;
	tell("VENICE-ADSP-PIL: step=5 adsp_init start pas=1 reloc=%u\n",
	    (adsp_plan.relocatable || force_mem_setup != 0u) ? 1u : 0u);
	venice_pil_trace_pause(trace_ms);
	if (!venice_pil_init_and_mem_setup(&adsp_plan, &v_pil.pas1_inited, &v_pil.adsp_hdr_page,
	    force_mem_setup != 0u, &hdr_pa, &init_rc, &init_ans, &mem_rc, &mem_ans, &err, &scm_rc)) {
		tell("VENICE-ADSP-PIL: step=5 adsp_init ok=0 pa=0x%llx rc=%d ans=0x%llx mem_rc=%d mem_ans=0x%llx\n",
		    (unsigned long long)hdr_pa, init_rc, (unsigned long long)init_ans, mem_rc, (unsigned long long)mem_ans);
		goto out_fail;
	}
	tell("VENICE-ADSP-PIL: step=5 adsp_init ok=1 pa=0x%llx rc=%d ans=0x%llx mem_rc=%d mem_ans=0x%llx\n",
	    (unsigned long long)hdr_pa, init_rc, (unsigned long long)init_ans, mem_rc, (unsigned long long)mem_ans);
	venice_pil_trace_pause(trace_ms);
	if (pil_step <= 5u) {
		err = "bisect_step5";
		goto out_fail;
	}

	/* Step 6: ADSP firmware (PAS 1) segment copy + BSS zero. */
	tell("VENICE-ADSP-PIL: step=6 adsp_copy start span=0x%x wimg=0x%x\n", adsp_plan.span_4k, pil_wimg);
	venice_pil_trace_pause(trace_ms);
	if (!venice_pil_copy_segments(board, &adsp_plan, "adsp", pil_wimg, &err)) {
		tell("VENICE-ADSP-PIL: step=6 adsp_copy ok=0 err=%s\n", err);
		goto out_fail;
	}
	tell("VENICE-ADSP-PIL: step=6 adsp_copy ok=1 segs=%u bss=%u\n",
	    adsp_plan.load_count, adsp_plan.bss_count);
	venice_pil_trace_pause(trace_ms);
	if (pil_step <= 6u) {
		err = "bisect_step6";
		goto out_fail;
	}

	/* Step 7: Prepare SMEM SMP2P 429 & authenticate/reset PAS ID 1, then wait & attach GLINK/QRTR. */
	tell("VENICE-ADSP-PIL: step=7 auth_adsp start wait_ms=%u\n", wait_ms);
	venice_pil_trace_pause(trace_ms);
	bool prep_ok = venice_pil_prepare_smp2p(part_off);
	struct smem_partition prt_pre;
	bzero(&prt_pre, sizeof(prt_pre));
	if (part_off != 0u) {
		struct hakios_smem area_pre = venice_pil_smem_area();
		(void)hakios_smem_peek(&area_pre, part_off, &prt_pre, sizeof(prt_pre));
	}
	tell("VENICE-ADSP-PIL: step=7 smp2p_prep ok=%u part=0x%x our_off=0x%x their_off=0x%x free=(0x%x,0x%x)\n",
	    prep_ok ? 1u : 0u, part_off, v_pil.our_smp2p_off, v_pil.their_smp2p_off,
	    prt_pre.free_uncached, prt_pre.free_cached);
	if (!prep_ok) {
		err = "smp2p_prep";
		goto out_fail;
	}
	ans = 0u;
	scm_rc = hakios_scm_call(SCM_64 | SCM_SIP | SCM_PAS_AUTH_AND_RESET, SCM_ONE_VALUE,
	    VENICE_ADSP_PAS_ID, 0u, 0u, &ans);
	tell("VENICE-ADSP-PIL: step=7 auth_adsp rc=%d ans=0x%llx\n",
	    scm_rc, (unsigned long long)ans);
	venice_pil_trace_pause(trace_ms);
	if (scm_rc != 0 || ans != 0u) {
		if (scm_rc == 0) scm_rc = (int)ans;
		err = "auth_adsp";
		goto out_fail;
	}
	v_pil.pas1_up = true;

	/* Phase 4: Poll SMP2P slave-kernel readiness / handover / fatal (or 1 non-blocking check if nowait=1). */
	uint32_t last_state = 0u;
	uint32_t elapsed_ms = 0u;
	uint32_t limit_ms = wait_ms;
	bool smp2p_negotiated = false;
	for (uint32_t pass = 0u; pass == 0u || elapsed_ms < limit_ms; pass++) {
		struct smp2p sw;
		if (venice_pil_read_theirs(&sw)) {
			venice_pil_negotiate_smp2p(&sw, &smp2p_negotiated);
			venice_pil_ack_restart(&sw);
			uint32_t st = venice_pil_slave_state(&sw);
			last_state = st;
			if ((st & VENICE_PIL_DSP_READY) != 0u && !v_pil.ready) {
				v_pil.ready = true;
				if (limit_ms > 0u && elapsed_ms + 1000u < limit_ms) {
					limit_ms = elapsed_ms + 1000u;
				}
			}
			if ((st & VENICE_PIL_DSP_HANDOVER) != 0u && !v_pil.handover) {
				v_pil.handover = true;
				if (v_pil.bw_held) {
					venice_pil_vote_bw(false, false);
				}
				if (v_pil.rails_held && venice_pil_rails(0u, false)) {
					v_pil.rails_held = false;
					v_pil.rails_dropped = true;
				}
			}
			if ((st & VENICE_PIL_DSP_FATAL) != 0u) {
				v_pil.fatal = true;
				err = "dsp_fatal";
				break;
			}
			if (v_pil.ready && v_pil.handover) {
				break;
			}
		}
		if (limit_ms == 0u) {
			break;
		}
		venice_pil_sleep_ms(1u, false);
		elapsed_ms++;
	}
	if (!v_pil.ready && !v_pil.fatal && nowait == 0u) {
		err = "wait_tmo";
	}
	venice_pil_dump_post(part_off, cacheline);

	/* Cold keep-up only. No sleep while the firmware waits for an ownership
	 * handover, no GLINK descriptors cached across the wait. */
	bool rx_window = false, rx_cancelled = false;
	uint64_t rx_start = 0u;
	if (v_pil.ready && v_pil.handover && !v_pil.fatal && !v_pil.rails_held &&
	    !v_pil.bw_held && keep_up != 0u && nowait == 0u) {
		bool waited = false;
		rx_window = venice_glink_start_window(&waited);
		rx_cancelled = !rx_window;
		if (rx_window) rx_start = now_us();
		if (rx_cancelled) {
			err = (venice_hfi_adsp_rx_handoff(VBOOT_READ) & VBOOT_STOPPED) ? "rx_stop" : "rx_busy";
		} else if (waited) {
			/* Check existing shared memory before publishing a transport. */
			struct smp2p refreshed;
			bool found = venice_pil_read_theirs(&refreshed);
			last_state = found ? venice_pil_slave_state(&refreshed) : 0u;
			v_pil.fatal = (last_state & VENICE_PIL_DSP_FATAL) != 0u;
			if (!found || v_pil.fatal || !(last_state & VENICE_PIL_DSP_READY) ||
			    !(last_state & VENICE_PIL_DSP_HANDOVER)) {
				v_pil.ready = false;
				err = v_pil.fatal ? "dsp_fatal" : "rx_state";
			}
		}
	}
	uint32_t gmarks[4] = { 0, 0, 0, 0 };
	uint32_t glink_ok = 0u;
	if (v_pil.ready && !v_pil.fatal && !rx_cancelled) {
		struct hakios_smem cur_sm = venice_pil_smem_area();
		struct smem_item gi[3];
		*sm = cur_sm;
		venice_adsp_smem_discover(sm, toc, toc_ok, part_off, cacheline);
		if (part_off != 0u &&
		    hakios_smem_items_of(sm, part_off, cacheline, gi, 1u, VENICE_ADSP_GLINK_DESC_ITEM) > 0u &&
		    gi[0].size >= 16u) {
			(void)hakios_smem_peek(sm, gi[0].offset, gmarks, sizeof(gmarks));
			glink_ok = 1u;
		}
		if (keep_up != 0u) {
			(void)venice_adsp_attach_qrtr(board, (const volatile uint8_t *)v_pil.smem_va,
			    v_pil.ipcc_va, false, gmarks, glink_ok != 0u);
		} else {
			venice_adsp_glink_probe_ex(gmarks[0], gmarks[1], gmarks[2], gmarks[3],
			    true, last_state, glink_ok != 0u, true);
		}
	}

	/* Also clear on skipped/failed QRTR, graph, and status revalidation. */
	if (rx_window) {
		(void)venice_hfi_adsp_rx_handoff(VBOOT_GLINK_DONE);
		tell("VENICE-ADSP-RXHELD: us=%llu\n", (unsigned long long)(now_us() - rx_start));
	}

	tell("VENICE-ADSP-BOOT: pas36=%u pas1=%u dtb_segs=%u adsp_segs=%u(bss=%u) "
	    "ready=%u handover=%u fatal=%u state=0x%x wait_ms=%u rails_drop=%u glink=%u keep=%u err=%s(%d) attached=0 fw_src=%s\n",
	    v_pil.pas36_up ? 1u : 0u, v_pil.pas1_up ? 1u : 0u, dtb_plan.load_count,
	    adsp_plan.load_count, adsp_plan.bss_count, v_pil.ready ? 1u : 0u,
	    v_pil.handover ? 1u : 0u, v_pil.fatal ? 1u : 0u, last_state, elapsed_ms,
	    !v_pil.rails_held ? 1u : 0u, glink_ok, keep_up, err, scm_rc,
	    v_pil.fw_src != NULL ? v_pil.fw_src : "none");

	venice_pil_fw_put(adsp_plan.hdr, adsp_plan.hdr_sz, adsp_plan.hdr_owned);
	venice_pil_fw_put(dtb_plan.hdr, dtb_plan.hdr_sz, dtb_plan.hdr_owned);
	if (v_pil.ready && !v_pil.fatal && keep_up != 0u) {
		return;
	}
	venice_adsp_teardown(false);
	venice_adsp_pil_teardown(false);
	return;

out_fail:
	tell("VENICE-ADSP-BOOT: pas36=%u pas1=%u dtb_segs=%u adsp_segs=%u(bss=%u) "
	    "ready=0 handover=0 fatal=0 state=0x%x wait_ms=0 rails_drop=%u glink=0 keep=%u err=%s(%d) attached=0 fw_src=%s\n",
	    v_pil.pas36_up ? 1u : 0u, v_pil.pas1_up ? 1u : 0u, dtb_plan.load_count,
	    adsp_plan.load_count, adsp_plan.bss_count, smp_in_state,
	    !v_pil.rails_held ? 1u : 0u, keep_up, err, scm_rc,
	    v_pil.fw_src != NULL ? v_pil.fw_src : "none");
	venice_pil_fw_put(adsp_plan.hdr, adsp_plan.hdr_sz, adsp_plan.hdr_owned);
	venice_pil_fw_put(dtb_plan.hdr, dtb_plan.hdr_sz, dtb_plan.hdr_owned);
	venice_adsp_teardown(false);
	venice_adsp_pil_teardown(false);
}

#endif /* VENICE_ADSP_PIL_H */
