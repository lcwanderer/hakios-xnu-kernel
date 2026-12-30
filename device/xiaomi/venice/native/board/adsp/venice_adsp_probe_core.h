/* SPDX-License-Identifier: APSL-2.0 */
/*
 * SM8950 ("venice", Xiaomi 18 M261DB) strictly read-only ADSP telemetry (adsp=1)
 * and bounded non-destructive discovery/probe (adsp=2):
 *   - TZ PAS capability + ADSP/DTB PAS support (ID 1 & ID 36) + firmware presence
 *   - SMEM $TOC / $PRT(0,2) item table discovery + GLINK lpass/QRTR/GPR/APR probe
 *   - Dual Cirrus Logic CS35L43 speaker amp (i2c3@0x00a8c000: 0x40 Top, 0x41 Bot)
 *     and reset GPIO (142/159) read-only probe with full GCC/TLMM/SE3 restore
 *
 * Strictly safe constraints:
 *   - Default adsp=0 (or omitted): caller never enters this file (100% no-op).
 *   - Never accesses gated LPASS QDSP6SS (0x07000000) MMIO or XPU/Hyp-protected
 *     ADSP PAS DRAM (0xa1400000 / 0xa1380000).
 *   - Never reads IPCC_RECEIVED (0x10) so pending doorbells are never stolen.
 *   - Every ml_io_map_unmappable() / ml_io_unmap() is strictly 16 KiB (0x4000) aligned.
 *   - adsp=1 performs zero writes to SMEM, AOSS QMP, IPCC, GCC, TLMM, SE3, or TZ PAS.
 *   - adsp=2 checks TLMM EGPIO ownership (gpio44/45) before voting GCC wrap1 SE3,
 *     restores SE3/TLMM/GCC immediately, and skips GLINK unless ADSP is live.
 */
#ifndef VENICE_ADSP_PROBE_CORE_H
#define VENICE_ADSP_PROBE_CORE_H

#pragma push_macro("printf")
#undef printf
#include "geni_i2c.h"
#pragma pop_macro("printf")

#define VENICE_SMEM_PHYS                0x82700000u
#define VENICE_SMEM_SIZE                0x00400000u
/* 0xa1400000 / 0xa1380000 ADSP PAS DRAM is XPU/Hyp-protected on SM8950: NEVER map or read */
#define VENICE_CMD_DB_PHYS              0x81c60000u
#define VENICE_CMD_DB_SIZE              0x00020000u
#define VENICE_AOSS_QMP_PHYS            0x0c300000u
#define VENICE_AOSS_QMP_SIZE            0x00000400u
#define VENICE_IPCC_PHYS                0x01106000u
#define VENICE_IPCC_SIZE                0x00001000u
#define VENICE_IPCC_REG_VER             0x08u
#define VENICE_XNU_PAGE_SIZE            0x00004000u
#define VENICE_XNU_PAGE_MASK            0x00003fffu
#ifndef VM_WIMG_IO
#define VM_WIMG_IO                      7
#endif

#define VENICE_PAS_AUDIO_ID             1u
#define VENICE_PAS_AUDIO_DTB_ID         36u     /* pebble_adsp_resource dtb_pas_id = 0x24 */
#define VENICE_IPCC_LPASS               3u
#define VENICE_IPCC_GLINK               0u

/* QUP1 SE3 (i2c3@0x00a8c000) + GCC + TLMM for dual CS35L43 speaker amps on M261DB */
#define VENICE_ADSP_GCC_PHYS            0x00100000ULL
#define VENICE_ADSP_GCC_SIZE            0x00060000u
#define VENICE_ADSP_GCC_VOTE_REG        0x00052008u
#define VENICE_ADSP_GCC_CBCR_2X         0x0002315cu     /* bit 18 */
#define VENICE_ADSP_GCC_CBCR_CORE       0x00023148u     /* bit 19 */
#define VENICE_ADSP_GCC_CBCR_MAXI       0x00023140u     /* bit 20 (HW_CTL) */
#define VENICE_ADSP_GCC_CBCR_SAHB       0x00023144u     /* bit 21 (HW_CTL) */
#define VENICE_ADSP_GCC_CBCR_S3         0x00018290u     /* bit 25 */
#define VENICE_ADSP_GCC_SE3_VOTE_MASK   0x023c0000u
#define VENICE_ADSP_GCC_S3_CMD_RCGR     0x000182a0u
#define VENICE_ADSP_GCC_S3_CFG_RCGR     0x000182a4u
#define VENICE_ADSP_GCC_S3_M            0x000182a8u
#define VENICE_ADSP_GCC_S3_N            0x000182acu
#define VENICE_ADSP_GCC_S3_D            0x000182b0u
#define VENICE_ADSP_GCC_CLK_OFF         (1u << 31)
#define VENICE_ADSP_GCC_RCG_UPDATE      (1u << 0)
#define VENICE_ADSP_GCC_RCG_ROOT_OFF    (1u << 31)
#define VENICE_ADSP_GCC_WAIT_US         500u

#define VENICE_ADSP_QUP1_COMMON_PHYS    0x00ac0000ULL
#define VENICE_ADSP_QUP1_COMMON_SIZE    0x00004000u
#define VENICE_ADSP_QUP_HW_VER          0x0004u
#define VENICE_ADSP_I2C3_SE_PHYS        0x00a8c000ULL
#define VENICE_ADSP_I2C3_SE_SIZE        0x00004000u
#define VENICE_ADSP_SE_STATUS_BUSY      0x00001001u

#define VENICE_ADSP_TLMM_I2C3_PHYS      0x0f12c000ULL   /* gpio44 (+0x0000 SDA), gpio45 (+0x1000 SCL) */
#define VENICE_ADSP_TLMM_I2C3_SIZE      0x00004000u
#define VENICE_ADSP_GPIO44_OFF          0x0000u
#define VENICE_ADSP_GPIO45_OFF          0x1000u
#define VENICE_ADSP_TLMM_RST_TOP_PHYS   0x0f18e000ULL   /* gpio142 cs35l43@40 reset */
#define VENICE_ADSP_TLMM_RST_BOT_PHYS   0x0f19f000ULL   /* gpio159 cs35l43@41 reset */
#define VENICE_ADSP_RST_SETTLE_MS       5u
#define VENICE_ADSP_TLMM_CTL_OFF        0x0000u
#define VENICE_ADSP_TLMM_IO_OFF         0x0004u
#define VENICE_ADSP_TLMM_CFG_LOW_MASK   0x03ffu
#define VENICE_ADSP_TLMM_PULL_UP        3u
#define VENICE_ADSP_TLMM_FUNC_GPIO      0u
#define VENICE_ADSP_TLMM_FUNC_QUP_I2C   1u
#define VENICE_ADSP_TLMM_CFG_OE         (1u << 9)
#define VENICE_ADSP_TLMM_CFG_EGPIO_PRES (1u << 11)
#define VENICE_ADSP_TLMM_CFG_EGPIO_EN   (1u << 12)
#define VENICE_ADSP_TLMM_IO_IN          (1u << 0)
#define VENICE_ADSP_TLMM_IO_OUT         (1u << 1)

#define VENICE_CS35L43_TOP_ADDR         0x40u
#define VENICE_CS35L43_BOT_ADDR         0x41u
#define VENICE_CS35L43_REG_DEVID        0x00000000u
#define VENICE_CS35L43_REG_REVID        0x00000004u
#define VENICE_CS35L43_REG_TESTKEY      0x00000040u
#define VENICE_CS35L43_REG_GLOBAL_EN    0x00002014u
#define VENICE_CS35L43_REG_BLK_EN       0x00002018u
#define VENICE_CS35L43_REG_PWR_CTRL3    0x0000201cu
#define VENICE_CS35L43_REG_PWR_ERR_STS  0x00002034u
#define VENICE_CS35L43_REG_PATCH_PWR    0x00002084u
#define VENICE_CS35L43_REG_PWRMGT_CTL   0x00002900u
#define VENICE_CS35L43_REG_PWRMGT_STS   0x0000290cu
#define VENICE_CS35L43_REG_PLL_CLK_CTRL 0x00002c04u
#define VENICE_CS35L43_REG_SAMPLE_RATE  0x00002c0cu
#define VENICE_CS35L43_REG_REFCLK_ZCD   0x00002d10u
#define VENICE_CS35L43_REG_FS_MON       0x00002d10u
#define VENICE_CS35L43_FS_MON_3072K     0x0003c024u /* cs35l43_fs_mon[5]: (0x3c<<12)|0x24 */
#define VENICE_CS35L43_REG_BST_VCTRL    0x00003800u /* boost_ctl_millivolt (cs35l43_component_probe 0x15b8) */
#define VENICE_CS35L43_REG_BST_CTL      0x00003804u /* classh / boost ctl (0x15e0/0x15fc) */
#define VENICE_CS35L43_REG_BST_IPK      0x00003808u /* bst-ipk-ma (0x1624; 4000mA -> 0x40) */
#define VENICE_CS35L43_REG_GPIO1_CTRL1  VENICE_CS35L43_REG_BST_VCTRL
#define VENICE_CS35L43_REG_GPIO2_CTRL1  VENICE_CS35L43_REG_BST_CTL
#define VENICE_CS35L43_REG_GPIO_CTRL    VENICE_CS35L43_REG_BST_IPK
#define VENICE_CS35L43_REG_ERRATA_3850  0x00003850u
#define VENICE_CS35L43_REG_ASP_EN1      0x00004800u
#define VENICE_CS35L43_REG_SP_RATE_CTRL 0x00004804u /* upstream CS35L41_SP_RATE_CTRL (0x28 = 6.144 MHz BCLK) */
#define VENICE_CS35L43_REG_ASP_CTRL1    VENICE_CS35L43_REG_SP_RATE_CTRL
#define VENICE_CS35L43_REG_ASP_CTRL2    0x00004808u
#define VENICE_CS35L43_REG_ASP_DATA1       0x0000480cu
#define VENICE_CS35L43_REG_SP_FRAME_TX_SLOT 0x00004810u /* upstream CS35L41_SP_FRAME_TX_SLOT (was mislabeled ASP_RAMPS) */
#define VENICE_CS35L43_REG_ASP_DATA5    0x00004820u /* ASPRX1[2:0], ASPRX2[10:8], ASPRX3[18:16] */
#define VENICE_CS35L43_REG_ASP_FRAME1   0x00004830u
#define VENICE_CS35L43_REG_ASP_FRAME5   0x00004840u
#define VENICE_CS35L43_REG_DACPCM1_IN   0x00004c00u
/* Read only. Vendor DAPM enums at .rodata 0x9c28, 0x9928, 0x99e8. */
#define VENICE_CS35L43_REG_DACPCM2_IN   0x00004c08u
#define VENICE_CS35L43_REG_DSP_RX1_SRC  0x00004c40u
#define VENICE_CS35L43_REG_DSP_RX2_SRC  0x00004c44u
#define VENICE_CS35L43_REG_DIG_PCM_VOL  0x00006000u
#define VENICE_CS35L43_REG_PCM_CFG_6010 0x00006010u
#define VENICE_CS35L43_REG_PCM_CFG_6200 0x00006200u
#define VENICE_CS35L43_REG_VPBR_CFG     0x00006404u /* upstream CS35L41/L36_VPBR_CFG (reset 0x02aa1905) */
#define VENICE_CS35L43_REG_BST_VPBR_CFG VENICE_CS35L43_REG_VPBR_CFG
#define VENICE_CS35L43_REG_NG_CFG       0x00006808u /* upstream CS35L41_NG_CFG noise gate (reset 0x33), NOT VPBR */
#define VENICE_CS35L43_REG_VPBR_CONFIG  VENICE_CS35L43_REG_NG_CFG
#define VENICE_CS35L43_NG_CFG_IDLE      0x00000033u /* stock idle noise gate (51) */
#define VENICE_CS35L43_NG_CFG_SPEAKER   0x00003f75u /* stock ODM sku_pebble speaker noise gate (16245) */
#define VENICE_CS35L43_DTS_VPBR_ENABLE   1u /* vendor_boot-0-merged.dts:3573-3606 (top & bot) */
#define VENICE_CS35L43_DTS_VPBR_REL_RATE 0u
#define VENICE_CS35L43_DTS_VPBR_WAIT     0u
#define VENICE_CS35L43_DTS_VPBR_ATK_RATE 0u
#define VENICE_CS35L43_DTS_VPBR_ATK_VOL  5u
#define VENICE_CS35L43_DTS_VPBR_MAX_ATT  6u
#define VENICE_CS35L43_DTS_VPBR_THLD     4u
#define VENICE_CS35L43_REG_AMP_CTRL     0x00006c00u
#define VENICE_CS35L43_REG_AMP_GAIN     0x00006c04u
#define VENICE_CS35L43_REG_ERRATA_7404  0x00007404u
#define VENICE_CS35L43_REG_ERRATA_7424  0x00007424u /* cs35l43_probe 0xd67c..0xd6b4 */
#define VENICE_CS35L43_REG_IRQ1_STAT    0x00010010u
#define VENICE_CS35L43_REG_IRQ1_STAT2   0x00010014u
#define VENICE_CS35L43_REG_IRQ1_STAT3   0x00010018u
#define VENICE_CS35L43_REG_IRQ1_STAT4   0x0001001cu
#define VENICE_CS35L43_REG_IRQ1_MASK1   0x00010110u
#define VENICE_CS35L43_REG_IRQ1_MASK2   0x00010114u
#define VENICE_CS35L43_REG_IRQ1_MASK3   0x00010118u
/* Read-only HALO core control. Vendor core base + 0x41000.
 * cs35l43_readable_reg 0x2e1c..0x2e24, 0x2f94..0x2f98. */
#define VENICE_CS35L43_REG_HALO_CORE_CTL 0x02bc1000u
#define VENICE_CS35L43_REG_HALO_12004   0x00012004u
#define VENICE_CS35L43_REG_HALO_12008   0x00012008u
#define VENICE_CS35L43_BST_IPK_4000MA   0x00000040u /* DTS cirrus,bst-ipk-ma = 0xfa0 */
#define VENICE_CS35L43_DEFAULT_GAIN     10u         /* +10.5 dB (was 16 = +16.5 dB; -6 dB headroom w/ pmc=0) */
#define VENICE_CS35L43_DEFAULT_BST_CTL  1u          /* 0x3804[1:0]: 0=ctrl-port, 1=Class-H tracking, 2=MDSYNC */
#define VENICE_CS35L43_DEVID_VAL        0x00035a43u
#define VENICE_CS35L43_I2C_HZ           400000u
#define VENICE_ADSP_BB_HALF_US          3u
#define VENICE_ADSP_BB_SCL_WAIT_US      500u

/* LPASS LPI TLMM (lpi_pinctrl@07F60000, clock-gated by LPASS_AUDIO_CORE) for quin_lpi_i2s1 */
#define VENICE_ADSP_LPI_TLMM_PHYS       0x07f60000ULL
#define VENICE_ADSP_LPI_TLMM_SIZE       0x00018000u   /* 6 * 16 KiB, covers gpio 0..22 @ +0x1000*n */
#define VENICE_ADSP_LPI_GPIO_STRIDE     0x1000u
#define VENICE_ADSP_LPI_CFG_OFF         0x0000u
#define VENICE_ADSP_LPI_IO_OFF          0x0004u
#define VENICE_ADSP_LPI_CFG_I2S1_ACTIVE 0x000002c4u   /* oe=1 (bit 9) | drv=8mA (3<<6) | func1 (1<<2) | bias=0 */
#define VENICE_ADSP_LPI_IO_OUT_HIGH     0x00000002u

#ifndef VENICE_GPR_HDR_WORD0
#define VENICE_GPR_HDR_WORD0(pkt_bytes) (0x00000060u | (((uint32_t)(pkt_bytes) & 0xffffu) << 8))
#endif
#ifndef VENICE_GPR_DOMAIN_ADSP
#define VENICE_GPR_DOMAIN_ADSP          2u
#endif
#ifndef VENICE_GPR_DOMAIN_APPS
#define VENICE_GPR_DOMAIN_APPS          3u
#endif
#ifndef VENICE_GPR_PORT_APM
#define VENICE_GPR_PORT_APM             1u
#define VENICE_GPR_PORT_PRM             2u
#define VENICE_GPR_PORT_SPF_CORE        3u
#define VENICE_GPR_PORT_AUDIO_PRM       7u
#define VENICE_GPR_PORT_AUDIO_PKT       0x17u
#define VENICE_APM_CMD_GET_SPA_STATE    0x01001021u
#define VENICE_APM_CMD_RSP_GET_SPA_STATE 0x02001007u
#define VENICE_GPR_IBASIC_RSP_RESULT    0x02001005u
#define VENICE_PRM_CMD_REQUEST_RSC      0x0100100fu
#define VENICE_PRM_CMD_RELEASE_RSC      0x01001010u
#define VENICE_PRM_CMD_RSP_REQUEST_RSC  0x02001002u
#define VENICE_PRM_CMD_RSP_RELEASE_RSC  0x02001003u
#define VENICE_PRM_MODULE_IID           2u
#define VENICE_PRM_PARAM_AUDIO_HW_CLK   0x0800102cu
#define VENICE_PRM_PARAM_LPASS_CORE     0x08001032u
#define VENICE_PRM_PARAM_LPASS_CPU_LPR  0x08001a6eu
#define VENICE_PRM_HW_CORE_LPASS        1u
#define VENICE_PRM_HW_CORE_AUDIO        2u
#define VENICE_PRM_CLK_ID_QUIN_MI2S_IBIT     0x00000208u
#define VENICE_PRM_CLK_ID_PRI_MI2S_IBIT      0x00000200u
#define VENICE_PRM_CLK_ID_QAIF_LPI_IF1_IBIT  0x00000502u
#define VENICE_PRM_CLK_ID_QAIF_RX0           0x00000508u
#define VENICE_PRM_CLK_ID_QAIF_PRI           0x00000500u
#define VENICE_PRM_CLK_ID_QUIN_MCLK          0x00000108u
#define VENICE_PRM_CLK_HZ_48K_TDM       6144000u
#define VENICE_PRM_CLK_ATTRI_COUPLE_NO  1u
#define VENICE_PRM_CLK_ATTRI_INV_COUPLE 4u
#endif
#define VENICE_QRTR_SVC_SERVREG         42u

#define VENICE_GLINK_CHANNELS           3u
#define VENICE_CH_IPCRTR                0u
#define VENICE_CH_ADSP_APPS             1u
#define VENICE_CH_APR_SVC               2u
#define VENICE_RX_PKT_CAP               4096u
#define VENICE_MAX_INTENTS              8u
#define VENICE_MAX_THEIR_INTENTS        32u

struct venice_glink_intent_slot {
	uint32_t id;
	uint32_t size;
	bool there;
	bool in_use;
};

struct venice_glink_chan {
	const char *name;
	uint32_t ours;
	uint32_t theirs;
	bool auto_open;
	bool asked;
	bool acknowledged;
	bool open;
	bool req_answered;
	bool req_granted;
	uint32_t our_intent_count;
	uint32_t our_intent_sizes[VENICE_MAX_INTENTS];
	uint32_t our_intent_fill[VENICE_MAX_INTENTS];
	bool our_intent_drop[VENICE_MAX_INTENTS];
	struct venice_glink_intent_slot their_intents[VENICE_MAX_THEIR_INTENTS];
};

static struct {
	volatile uint32_t glink_active;
	volatile uint32_t tearing_down;

	const volatile uint8_t *smem_va;
	vm_offset_t smem_map_va;
	uint32_t smem_map_sz;
	uint32_t smem_sz;
	vm_offset_t ipcc_va;
	vm_offset_t ipcc_map_va;
	uint32_t ipcc_map_sz;
	uint32_t ipcc_sz;

	uint32_t glink_desc;
	uint32_t glink_our;
	uint32_t glink_our_sz;
	uint32_t glink_their;
	uint32_t glink_their_sz;

	uint32_t features;
	bool agreed;
	bool broken;
	uint32_t tx_msgs;
	uint32_t rx_msgs;

	struct venice_glink_chan ch[VENICE_GLINK_CHANNELS];
	char others[4][33];

	bool qrtr_hello_tx;
	bool qrtr_hello_rx;
	bool qrtr_lookup_tx;
	uint32_t qrtr_peer_node;
	uint32_t qrtr_svcs;
	bool qrtr_servreg;
	uint32_t qrtr_first_svcs[4];

	bool gpr_sent;
	bool gpr_rsp;
	uint32_t gpr_rsp_op;
	uint32_t gpr_apm_state;

	bool apr_sent;
	bool apr_rsp;
	uint32_t apr_state;

	uint8_t rx_pkt_buf[VENICE_RX_PKT_CAP];
} v_adsp;

static void venice_adsp_teardown(bool irq_safe);
static bool venice_adsp_attach_qrtr(const struct hakios_board *board, const volatile uint8_t *smem_va,
    vm_offset_t ipcc_va, bool already_live, const uint32_t gmarks[4], bool glink_ok);

static inline void
venice_barrier(void)
{
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
#if defined(__arm64__) || defined(__aarch64__)
	__asm__ volatile ("dmb sy" ::: "memory");
#endif
}

static vm_offset_t
venice_adsp_map_unmappable(uint64_t phys, uint32_t size, unsigned int wimg,
    vm_offset_t *map_base_out, uint32_t *map_sz_out)
{
	uint64_t page_off = phys & (uint64_t)VENICE_XNU_PAGE_MASK;
	uint64_t aligned_pa = phys & ~(uint64_t)VENICE_XNU_PAGE_MASK;
	uint32_t aligned_sz = (uint32_t)((size + (uint32_t)page_off + VENICE_XNU_PAGE_MASK) & ~VENICE_XNU_PAGE_MASK);
	vm_offset_t base = ml_io_map_unmappable((vm_offset_t)aligned_pa, aligned_sz, wimg);

	if (base == 0) {
		*map_base_out = 0;
		*map_sz_out = 0;
		return 0;
	}
	*map_base_out = base;
	*map_sz_out = aligned_sz;
	return base + (vm_offset_t)page_off;
}

static void
venice_adsp_unmap(vm_offset_t map_base, uint32_t map_sz)
{
	if (map_base != 0 && map_sz != 0) {
		ml_io_unmap(map_base, map_sz);
	}
}

static uint32_t
venice_smem_rd32(uint32_t off)
{
	uint32_t val = 0;

	if (v_adsp.smem_va == NULL || off > v_adsp.smem_sz || 4u > v_adsp.smem_sz - off) {
		return 0;
	}
	if (((uintptr_t)v_adsp.smem_va & 3u) == 0u && (off & 3u) == 0u) {
		const volatile uint32_t *p = (const volatile uint32_t *)(const volatile void *)(v_adsp.smem_va + off);
		return *p;
	}
	struct hakios_smem sm = { v_adsp.smem_va, v_adsp.smem_sz };
	(void)hakios_smem_peek(&sm, off, &val, sizeof(val));
	return val;
}

static void
venice_smem_wr32(uint32_t off, uint32_t val)
{
	volatile uint8_t *dst = (volatile uint8_t *)(uintptr_t)v_adsp.smem_va;

	if (dst == NULL || off > v_adsp.smem_sz || 4u > v_adsp.smem_sz - off) {
		return;
	}
	if (((uintptr_t)dst & 3u) == 0u && (off & 3u) == 0u) {
		volatile uint32_t *p = (volatile uint32_t *)(volatile void *)(dst + off);
		*p = val;
		return;
	}
	for (uint32_t i = 0; i < 4u; i++) {
		dst[off + i] = (uint8_t)((val >> (8u * i)) & 0xffu);
	}
}

static bool
adsp_is_sm8950(const struct hakios_board *board)
{
	return board != NULL && board->soc != NULL && strcmp(board->soc, "sm8950") == 0;
}

static void
venice_adsp_tz_probe(int *avail_out, int *audio_fast_out, int *audio_slow_out)
{
	uint64_t ans = 0;
	int avail_rc = hakios_scm_call(SCM_FAST | SCM_64 | SCM_SIP | SCM_IS_CALL_AVAILABLE,
	    SCM_ONE_VALUE, SCM_64 | SCM_SIP | SCM_PAS_IS_SUPPORTED, 0, 0, &ans);
	*avail_out = (avail_rc == 0 && ans != 0) ? 1 : 0;

	ans = 0;
	int fast_rc = hakios_scm_call(SCM_FAST | SCM_64 | SCM_SIP | SCM_PAS_IS_SUPPORTED,
	    SCM_ONE_VALUE, VENICE_PAS_AUDIO_ID, 0, 0, &ans);
	*audio_fast_out = (fast_rc == 0 && ans != 0) ? 1 : 0;

	ans = 0;
	int slow_rc = hakios_scm_call(SCM_64 | SCM_SIP | SCM_PAS_IS_SUPPORTED,
	    SCM_ONE_VALUE, VENICE_PAS_AUDIO_ID, 0, 0, &ans);
	*audio_slow_out = (slow_rc == 0 && ans != 0) ? 1 : 0;
}

static void
venice_adsp_peek_rx(const struct hakios_smem *sm, uint32_t their_off, uint32_t their_sz,
    uint32_t tail, uint32_t head, char *out, size_t out_cap)
{
	uint32_t cursor = tail;
	uint32_t unread = glink_queue_unread(head, tail, their_sz);
	size_t pos = 0;

	out[0] = '-';
	out[1] = '\0';
	if (unread < sizeof(struct glink_message) || !glink_queues_usable(their_sz, their_sz)) {
		return;
	}
	for (uint32_t n = 0; n < 8u && glink_queue_unread(head, cursor, their_sz) >= sizeof(struct glink_message); n++) {
		struct glink_message msg;
		uint32_t piece = 0;
		uint32_t words[2] = { 0, 0 };
		uint64_t whole;
		uint32_t msg_len;

		glink_queue_peek(sm->at + their_off, their_sz, cursor, 0, &msg, sizeof(msg));
		if (msg.command == GLINK_DATA || msg.command == GLINK_DATA_MORE) {
			if (glink_queue_unread(head, cursor, their_sz) < 16u) {
				break;
			}
			glink_queue_peek(sm->at + their_off, their_sz, cursor, 8u, words, sizeof(words));
			piece = words[0];
		}
		whole = glink_message_length(&msg, piece);
		if (whole < sizeof(msg) || whole > their_sz - 8u) {
			break;
		}
		msg_len = (uint32_t)whole;
		if (glink_queue_unread(head, cursor, their_sz) < msg_len) {
			break;
		}
		if (pos > 0 && pos + 2 < out_cap) {
			out[pos++] = '|';
		}
		if (msg.command == GLINK_OPEN) {
			char cname[24];
			uint32_t clen = msg.param2 < sizeof(cname) - 1u ? msg.param2 : (uint32_t)(sizeof(cname) - 1u);
			bzero(cname, sizeof(cname));
			glink_queue_peek(sm->at + their_off, their_sz, cursor, sizeof(msg), cname, clen);
			printable(cname, sizeof(cname), cname, clen);
			int w = snprintf(out + pos, out_cap - pos, "open(%s)", cname);
			if (w > 0) pos += (size_t)w < out_cap - pos ? (size_t)w : out_cap - pos - 1;
		} else if (msg.command == GLINK_VERSION || msg.command == GLINK_VERSION_ACK) {
			int w = snprintf(out + pos, out_cap - pos, "%s(%u)",
			    msg.command == GLINK_VERSION ? "ver" : "vack", msg.param1);
			if (w > 0) pos += (size_t)w < out_cap - pos ? (size_t)w : out_cap - pos - 1;
		} else {
			int w = snprintf(out + pos, out_cap - pos, "c%u", msg.command);
			if (w > 0) pos += (size_t)w < out_cap - pos ? (size_t)w : out_cap - pos - 1;
		}
		cursor = glink_queue_after(cursor, msg_len, their_sz);
		if (pos + 4 >= out_cap) {
			break;
		}
	}
}

static uint32_t
venice_glink_room(void)
{
	return glink_queue_room(venice_smem_rd32(v_adsp.glink_desc + GLINK_OUR_HEAD),
	    venice_smem_rd32(v_adsp.glink_desc + GLINK_OUR_TAIL), v_adsp.glink_our_sz);
}

static void
venice_glink_ring(void)
{
	if (v_adsp.ipcc_va != 0) {
		wr(v_adsp.ipcc_va + IPCC_SEND, (VENICE_IPCC_LPASS << 16) | VENICE_IPCC_GLINK);
	}
}

static bool
venice_glink_put(const void *first, uint32_t first_len, const void *second, uint32_t second_len)
{
	volatile uint8_t *queue = (volatile uint8_t *)(uintptr_t)v_adsp.smem_va + v_adsp.glink_our;
	uint32_t head = venice_smem_rd32(v_adsp.glink_desc + GLINK_OUR_HEAD);
	uint32_t length = first_len + second_len;
	uint32_t padded = (length + 7u) & ~7u;

	if (v_adsp.smem_va == NULL || v_adsp.glink_our_sz < GLINK_SMALLEST_QUEUE || venice_glink_room() < padded) {
		return false;
	}
	(void)glink_queue_put(queue, v_adsp.glink_our_sz, head, first, first_len, second, second_len);
	venice_barrier();
	venice_smem_wr32(v_adsp.glink_desc + GLINK_OUR_HEAD, glink_queue_after(head, padded, v_adsp.glink_our_sz));
	venice_barrier();
	venice_glink_ring();
	v_adsp.tx_msgs++;
	return true;
}

static bool
venice_glink_say(uint32_t cmd, uint32_t param1, uint32_t param2, const void *more, uint32_t more_len)
{
	struct glink_message msg;
	msg.command = (uint16_t)cmd;
	msg.param1 = (uint16_t)param1;
	msg.param2 = param2;
	return venice_glink_put(&msg, (uint32_t)sizeof(msg), more, more_len);
}

static struct venice_glink_chan *
venice_ch_by_theirs(uint32_t theirs)
{
	for (uint32_t i = 0; i < VENICE_GLINK_CHANNELS; i++) {
		if (v_adsp.ch[i].theirs != 0 && v_adsp.ch[i].theirs == theirs) {
			return &v_adsp.ch[i];
		}
	}
	return NULL;
}

static struct venice_glink_chan *
venice_ch_by_name(const char *name)
{
	for (uint32_t i = 0; i < VENICE_GLINK_CHANNELS; i++) {
		if (strcmp(name, v_adsp.ch[i].name) == 0) {
			return &v_adsp.ch[i];
		}
	}
	return NULL;
}

static bool
venice_glink_offer(struct venice_glink_chan *ch, uint32_t size)
{
	uint32_t idx = ch->our_intent_count;
	uint32_t words[2];

	if (idx >= VENICE_MAX_INTENTS || size == 0 || size > VENICE_RX_PKT_CAP) {
		return false;
	}
	ch->our_intent_sizes[idx] = size;
	ch->our_intent_fill[idx] = 0;
	ch->our_intent_drop[idx] = false;
	ch->our_intent_count = idx + 1u;
	words[0] = size;
	words[1] = idx + 1u;
	return venice_glink_say(GLINK_INTENT, ch->ours, 1u, words, (uint32_t)sizeof(words));
}

static void
venice_glink_open_local(struct venice_glink_chan *ch)
{
	char name[32];
	uint32_t nlen;

	if (ch->asked) {
		return;
	}
	bzero(name, sizeof(name));
	nlen = (uint32_t)strlen(ch->name) + 1u;
	if (nlen > sizeof(name)) {
		nlen = sizeof(name);
	}
	strlcpy(name, ch->name, sizeof(name));
	if (venice_glink_say(GLINK_OPEN, ch->ours, nlen, name, (nlen + 7u) & ~7u)) {
		ch->asked = true;
	}
}

static bool
venice_glink_send_data(struct venice_glink_chan *ch, const void *data, uint32_t len)
{
	struct {
		struct glink_message msg;
		uint32_t size;
		uint32_t left;
	} hdr;
	int found = -1;

	if (!ch->open || len == 0 || len + sizeof(hdr) + 8u > v_adsp.glink_our_sz - GLINK_RESERVE) {
		return false;
	}
	for (uint32_t n = 0; n < VENICE_MAX_THEIR_INTENTS; n++) {
		if (!ch->their_intents[n].there || ch->their_intents[n].in_use || ch->their_intents[n].size < len) {
			continue;
		}
		if (found < 0 || ch->their_intents[n].size < ch->their_intents[found].size) {
			found = (int)n;
		}
	}
	if (found < 0 || venice_glink_room() < ((len + (uint32_t)sizeof(hdr) + 7u) & ~7u)) {
		return false;
	}
	ch->their_intents[found].in_use = true;
	hdr.msg.command = GLINK_DATA;
	hdr.msg.param1 = (uint16_t)ch->ours;
	hdr.msg.param2 = ch->their_intents[found].id;
	hdr.size = len;
	hdr.left = 0;
	return venice_glink_put(&hdr, (uint32_t)sizeof(hdr), data, len);
}

static void
venice_qrtr_send(uint32_t type, uint32_t from_port, uint32_t to_node, uint32_t to_port, const void *data, uint32_t len)
{
	uint8_t buf[sizeof(struct qrtr_header) + 32];
	struct qrtr_header *qh = (struct qrtr_header *)(void *)buf;
	uint32_t padded = (len + 3u) & ~3u;

	if (len > 32u) {
		return;
	}
	bzero(buf, sizeof(buf));
	qh->version = 1u;
	qh->type = type;
	qh->from_node = QRTR_US;
	qh->from_port = from_port;
	qh->size = len;
	qh->to_node = to_node;
	qh->to_port = to_port;
	if (len > 0u) {
		memcpy(buf + sizeof(*qh), data, len);
	}
	(void)venice_glink_send_data(&v_adsp.ch[VENICE_CH_IPCRTR], buf, (uint32_t)sizeof(*qh) + padded);
}

static void
venice_handle_qrtr_pkt(const uint8_t *data, uint32_t len)
{
	struct qrtr_header hdr;
	struct qrtr_control ctrl;
	uint32_t at = 0;

	if (qrtr_frame(data, len, &hdr, &at) != QRTR_FRAME_OK) {
		return;
	}
	if (hdr.to_port != QRTR_CONTROL || hdr.size < sizeof(ctrl.command)) {
		return;
	}
	bzero(&ctrl, sizeof(ctrl));
	memcpy(&ctrl, data + at, hdr.size < sizeof(ctrl) ? hdr.size : sizeof(ctrl));
	if (ctrl.command == QRTR_HELLO) {
		v_adsp.qrtr_hello_rx = true;
		v_adsp.qrtr_peer_node = hdr.from_node;
		if (!v_adsp.qrtr_hello_tx) {
			struct qrtr_control hello;
			bzero(&hello, sizeof(hello));
			hello.command = QRTR_HELLO;
			venice_qrtr_send(QRTR_HELLO, QRTR_CONTROL, hdr.from_node, QRTR_CONTROL, &hello, (uint32_t)sizeof(hello));
			v_adsp.qrtr_hello_tx = true;
		}
	} else if (ctrl.command == QRTR_NEW_SERVER && hdr.size >= sizeof(ctrl)) {
		uint32_t svc = ctrl.words[0];
		if (svc == VENICE_QRTR_SVC_SERVREG) {
			v_adsp.qrtr_servreg = true;
		}
		if (v_adsp.qrtr_svcs < 4u) {
			v_adsp.qrtr_first_svcs[v_adsp.qrtr_svcs] = svc;
		}
		v_adsp.qrtr_svcs++;
	}
}

static void
venice_handle_gpr_pkt(const uint8_t *data, uint32_t len)
{
	uint32_t w0 = 0, opcode = 0, hdr_bytes = 0;

	if (len < 24u) {
		return;
	}
	memcpy(&w0, data, 4u);
	memcpy(&opcode, data + 20u, 4u);
	hdr_bytes = ((w0 >> 4) & 0xfu) * 4u;
	if (hdr_bytes < 24u || hdr_bytes > len) {
		return;
	}
	if (opcode == VENICE_APM_CMD_RSP_GET_SPA_STATE || opcode == VENICE_GPR_IBASIC_RSP_RESULT) {
		v_adsp.gpr_rsp = true;
		v_adsp.gpr_rsp_op = opcode;
		if (opcode == VENICE_APM_CMD_RSP_GET_SPA_STATE && len >= hdr_bytes + 4u) {
			memcpy(&v_adsp.gpr_apm_state, data + hdr_bytes, 4u);
		} else if (opcode == VENICE_GPR_IBASIC_RSP_RESULT && len >= hdr_bytes + 8u) {
			memcpy(&v_adsp.gpr_apm_state, data + hdr_bytes + 4u, 4u);
		}
	}
}

static void
venice_handle_apr_pkt(const uint8_t *data, uint32_t len)
{
	struct apr_header hdr;
	uint32_t hlen;

	if (len < sizeof(hdr)) {
		return;
	}
	memcpy(&hdr, data, sizeof(hdr));
	hlen = ((uint32_t)(hdr.field >> 4) & 0xfu) * 4u;
	if (hlen < sizeof(hdr) || hlen > len) {
		return;
	}
	if (hdr.opcode == AVCS_CMDRSP_ADSP_EVENT_GET_STATE && len >= hlen + 4u) {
		v_adsp.apr_rsp = true;
		memcpy(&v_adsp.apr_state, data + hlen, 4u);
	}
}

static void
venice_glink_dispatch(struct venice_glink_chan *ch, const uint8_t *data, uint32_t len)
{
	if (ch == &v_adsp.ch[VENICE_CH_IPCRTR]) {
		venice_handle_qrtr_pkt(data, len);
	} else if (ch == &v_adsp.ch[VENICE_CH_ADSP_APPS]) {
		venice_handle_gpr_pkt(data, len);
	} else if (ch == &v_adsp.ch[VENICE_CH_APR_SVC]) {
		venice_handle_apr_pkt(data, len);
	}
}

static void
venice_glink_advance(uint32_t count)
{
	venice_barrier();
	venice_smem_wr32(v_adsp.glink_desc + GLINK_THEIR_TAIL,
	    glink_queue_after(venice_smem_rd32(v_adsp.glink_desc + GLINK_THEIR_TAIL), count, v_adsp.glink_their_sz));
}

static void
venice_glink_pump(void)
{
	struct glink_message msg;
	char name[33];

	while (!v_adsp.broken && v_adsp.smem_va != NULL) {
		uint32_t head = venice_smem_rd32(v_adsp.glink_desc + GLINK_THEIR_HEAD);
		uint32_t tail = venice_smem_rd32(v_adsp.glink_desc + GLINK_THEIR_TAIL);
		uint32_t waiting = glink_queue_unread(head, tail, v_adsp.glink_their_sz);
		uint32_t words[2] = { 0, 0 };
		uint32_t piece = 0, msg_len;
		uint64_t whole;
		struct venice_glink_chan *ch;

		venice_barrier();
		if (waiting < sizeof(msg)) {
			break;
		}
		glink_queue_peek(v_adsp.smem_va + v_adsp.glink_their, v_adsp.glink_their_sz, tail, 0, &msg, sizeof(msg));
		if (msg.command == GLINK_DATA || msg.command == GLINK_DATA_MORE) {
			if (waiting < 16u) {
				break;
			}
			glink_queue_peek(v_adsp.smem_va + v_adsp.glink_their, v_adsp.glink_their_sz, tail, 8u, words, sizeof(words));
			piece = words[0];
		}
		whole = glink_message_length(&msg, piece);
		if (whole < sizeof(msg) || whole > v_adsp.glink_their_sz - 8u) {
			v_adsp.broken = true;
			break;
		}
		msg_len = (uint32_t)whole;
		if (waiting < msg_len) {
			break;
		}
		v_adsp.rx_msgs++;

		switch (msg.command) {
		case GLINK_VERSION:
			if (msg.param1 == GLINK_VERSION_1) {
				v_adsp.features &= msg.param2;
			}
			venice_glink_advance(msg_len);
			(void)venice_glink_say(GLINK_VERSION_ACK, GLINK_VERSION_1, v_adsp.features, NULL, 0);
			break;
		case GLINK_VERSION_ACK:
			venice_glink_advance(msg_len);
			if (msg.param1 == GLINK_VERSION_1 && msg.param2 == v_adsp.features) {
				v_adsp.agreed = true;
			} else if (msg.param1 != 0) {
				v_adsp.features &= msg.param2;
				(void)venice_glink_say(GLINK_VERSION, GLINK_VERSION_1, v_adsp.features, NULL, 0);
			}
			break;
		case GLINK_OPEN:
			bzero(name, sizeof(name));
			glink_queue_peek(v_adsp.smem_va + v_adsp.glink_their, v_adsp.glink_their_sz, tail,
			    (uint32_t)sizeof(msg), name, msg.param2 < sizeof(name) - 1u ? msg.param2 : (uint32_t)(sizeof(name) - 1u));
			venice_glink_advance(msg_len);
			ch = venice_ch_by_name(name);
			if (ch == NULL) {
				printable(name, sizeof(name), name, sizeof(name));
				for (uint32_t i = 0; i < 4u; i++) {
					if (v_adsp.others[i][0] == '\0') {
						strlcpy(v_adsp.others[i], name, sizeof(v_adsp.others[i]));
						break;
					}
				}
				break;
			}
			ch->theirs = msg.param1;
			(void)venice_glink_say(GLINK_OPEN_ACK, ch->theirs, 0, NULL, 0);
			venice_glink_open_local(ch);
			break;
		case GLINK_OPEN_ACK:
			venice_glink_advance(msg_len);
			for (uint32_t c = 0; c < VENICE_GLINK_CHANNELS; c++) {
				if (msg.param1 == v_adsp.ch[c].ours) {
					v_adsp.ch[c].acknowledged = true;
				}
			}
			break;
		case GLINK_INTENT:
			ch = venice_ch_by_theirs(msg.param1);
			for (uint32_t i = 0; ch != NULL && i < msg.param2; i++) {
				int place = -1;
				uint32_t iw[2] = { 0, 0 };
				glink_queue_peek(v_adsp.smem_va + v_adsp.glink_their, v_adsp.glink_their_sz, tail, 8u + 8u * i, iw, sizeof(iw));
				for (uint32_t n = 0; n < VENICE_MAX_THEIR_INTENTS; n++) {
					if (ch->their_intents[n].there && ch->their_intents[n].id == iw[1]) {
						place = (int)n;
						break;
					}
					if (!ch->their_intents[n].there && place < 0) {
						place = (int)n;
					}
				}
				if (place >= 0) {
					ch->their_intents[place].there = true;
					ch->their_intents[place].in_use = false;
					ch->their_intents[place].size = iw[0];
					ch->their_intents[place].id = iw[1];
				}
			}
			venice_glink_advance(msg_len);
			break;
		case GLINK_DONE:
		case GLINK_DONE_REUSE:
			ch = venice_ch_by_theirs(msg.param1);
			for (uint32_t n = 0; ch != NULL && n < VENICE_MAX_THEIR_INTENTS; n++) {
				if (ch->their_intents[n].there && ch->their_intents[n].id == msg.param2) {
					ch->their_intents[n].in_use = false;
					ch->their_intents[n].there = (msg.command == GLINK_DONE_REUSE);
				}
			}
			venice_glink_advance(msg_len);
			break;
		case GLINK_INTENT_REQUEST:
			venice_glink_advance(msg_len);
			if ((ch = venice_ch_by_theirs(msg.param1)) != NULL) {
				bool ok = venice_glink_offer(ch, msg.param2);
				(void)venice_glink_say(GLINK_INTENT_REQUEST_ACK, ch->ours, ok ? 1u : 0u, NULL, 0);
			}
			break;
		case GLINK_INTENT_REQUEST_ACK:
			venice_glink_advance(msg_len);
			if ((ch = venice_ch_by_theirs(msg.param1)) != NULL) {
				ch->req_answered = true;
				ch->req_granted = (msg.param2 != 0);
			}
			break;
		case GLINK_DATA:
		case GLINK_DATA_MORE: {
			uint32_t slot = msg.param2 - 1u;
			ch = venice_ch_by_theirs(msg.param1);
			if (ch == NULL || msg.param2 == 0 || slot >= ch->our_intent_count) {
				venice_glink_advance(msg_len);
				break;
			}
			if (ch->our_intent_drop[slot] || words[0] > ch->our_intent_sizes[slot] - ch->our_intent_fill[slot] ||
			    words[0] > VENICE_RX_PKT_CAP - ch->our_intent_fill[slot]) {
				ch->our_intent_drop[slot] = (words[1] != 0);
				ch->our_intent_fill[slot] = 0;
				venice_glink_advance(msg_len);
				if (words[1] == 0) {
					(void)venice_glink_say(GLINK_DONE_REUSE, ch->ours, msg.param2, NULL, 0);
				}
				break;
			}
			glink_queue_peek(v_adsp.smem_va + v_adsp.glink_their, v_adsp.glink_their_sz, tail, 16u,
			    v_adsp.rx_pkt_buf + ch->our_intent_fill[slot], words[0]);
			ch->our_intent_fill[slot] += words[0];
			venice_glink_advance(msg_len);
			if (words[1] == 0) {
				venice_glink_dispatch(ch, v_adsp.rx_pkt_buf, ch->our_intent_fill[slot]);
				ch->our_intent_fill[slot] = 0;
				(void)venice_glink_say(GLINK_DONE_REUSE, ch->ours, msg.param2, NULL, 0);
			}
			break;
		}
		case GLINK_READ_NOTIFY:
			venice_glink_advance(msg_len);
			venice_glink_ring();
			break;
		case GLINK_CLOSE:
			venice_glink_advance(msg_len);
			(void)venice_glink_say(GLINK_CLOSE_ACK, msg.param1, 0, NULL, 0);
			if ((ch = venice_ch_by_theirs(msg.param1)) != NULL) {
				if (ch->asked) {
					(void)venice_glink_say(GLINK_CLOSE, ch->ours, 0, NULL, 0);
				}
				ch->open = false;
				ch->theirs = 0;
				ch->asked = false;
				ch->acknowledged = false;
				ch->our_intent_count = 0;
			}
			break;
		case GLINK_CLOSE_ACK:
		case GLINK_SIGNALS:
			venice_glink_advance(msg_len);
			break;
		default:
			v_adsp.broken = true;
			break;
		}

		for (uint32_t c = 0; c < VENICE_GLINK_CHANNELS; c++) {
			ch = &v_adsp.ch[c];
			if (ch->theirs != 0 && ch->acknowledged && !ch->open) {
				ch->open = true;
				if (c == VENICE_CH_IPCRTR) {
					(void)venice_glink_offer(ch, 2048u);
					(void)venice_glink_offer(ch, 4096u);
				} else {
					(void)venice_glink_offer(ch, 512u);
					(void)venice_glink_offer(ch, 2048u);
				}
			}
		}
	}
}

static void
venice_adsp_glink_probe_ex(uint32_t our_tail, uint32_t our_head, uint32_t their_tail, uint32_t their_head,
    bool smp_in_ok, uint32_t smp_in_state, bool glink_items_ok, bool override_live)
{
	uint32_t force = 0, reset_marks = 0, probe_ms = 400;
	uint32_t their_unread = glink_items_ok ? glink_queue_unread(their_head, their_tail, v_adsp.glink_their_sz) : 0;
	bool smp_ready = override_live || (smp_in_ok && (smp_in_state & 0x1u) != 0 && (smp_in_state & 0x2u) == 0);
	bool dsp_fatal = !override_live && smp_in_ok && (smp_in_state & 0x2u) != 0;

	PE_parse_boot_argn("adsp_force", &force, sizeof(force));
	PE_parse_boot_argn("adsp_reset_glink", &reset_marks, sizeof(reset_marks));
	PE_parse_boot_argn("adsp_probe_ms", &probe_ms, sizeof(probe_ms));
	if (probe_ms < 50u) {
		probe_ms = 50u;
	} else if (probe_ms > 2000u) {
		probe_ms = 2000u;
	}

	if (!glink_items_ok || v_adsp.ipcc_va == 0 || (dsp_fatal && force == 0) ||
	    (!smp_ready && their_unread < sizeof(struct glink_message) && force == 0)) {
		tell("VENICE-ADSP: glink_probe=skipped(not_live glink=%u smp_in=%u st=0x%x rx_unread=%u)\n",
		    glink_items_ok ? 1u : 0u, smp_in_ok ? 1u : 0u, smp_in_state, their_unread);
		venice_adsp_teardown(false);
		return;
	}

	if ((our_tail != 0 || our_head != 0 || their_tail != 0) && reset_marks == 0) {
		tell("VENICE-ADSP: glink_probe=skipped(nonzero_marks our=%u/%u their=%u/%u)\n",
		    our_tail, our_head, their_tail, their_head);
		venice_adsp_teardown(false);
		return;
	}
	if (reset_marks != 0) {
		venice_smem_wr32(v_adsp.glink_desc + GLINK_OUR_HEAD, 0);
		venice_smem_wr32(v_adsp.glink_desc + GLINK_THEIR_TAIL, 0);
		venice_barrier();
	}

	v_adsp.features = GLINK_INTENT_REUSE;
	v_adsp.agreed = false;
	v_adsp.broken = false;
	v_adsp.tx_msgs = 0;
	v_adsp.rx_msgs = 0;
	for (uint32_t c = 0; c < VENICE_GLINK_CHANNELS; c++) {
		bzero(&v_adsp.ch[c], sizeof(v_adsp.ch[c]));
		v_adsp.ch[c].ours = c + 1u;
	}
	v_adsp.ch[VENICE_CH_IPCRTR].name = "IPCRTR";
	v_adsp.ch[VENICE_CH_IPCRTR].auto_open = true;
	v_adsp.ch[VENICE_CH_ADSP_APPS].name = "adsp_apps";
	v_adsp.ch[VENICE_CH_ADSP_APPS].auto_open = true;
	v_adsp.ch[VENICE_CH_APR_SVC].name = "apr_audio_svc";
	v_adsp.ch[VENICE_CH_APR_SVC].auto_open = false;

	bzero(v_adsp.others, sizeof(v_adsp.others));
	v_adsp.qrtr_hello_tx = v_adsp.qrtr_hello_rx = v_adsp.qrtr_lookup_tx = false;
	v_adsp.qrtr_peer_node = v_adsp.qrtr_svcs = 0;
	v_adsp.qrtr_servreg = false;
	bzero(v_adsp.qrtr_first_svcs, sizeof(v_adsp.qrtr_first_svcs));
	v_adsp.gpr_sent = v_adsp.gpr_rsp = false;
	v_adsp.gpr_rsp_op = v_adsp.gpr_apm_state = 0;
	v_adsp.apr_sent = v_adsp.apr_rsp = false;
	v_adsp.apr_state = 0;

	__atomic_store_n(&v_adsp.tearing_down, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&v_adsp.glink_active, 1u, __ATOMIC_RELEASE);

	(void)venice_glink_say(GLINK_VERSION, GLINK_VERSION_1, v_adsp.features, NULL, 0);

	for (uint32_t ms = 0; ms < probe_ms && !v_adsp.broken; ms++) {
		venice_glink_pump();
		if (v_adsp.agreed) {
			for (uint32_t c = 0; c < VENICE_GLINK_CHANNELS; c++) {
				if (v_adsp.ch[c].auto_open && !v_adsp.ch[c].asked) {
					venice_glink_open_local(&v_adsp.ch[c]);
				}
			}
		}
		if (v_adsp.ch[VENICE_CH_IPCRTR].open && !v_adsp.qrtr_hello_tx) {
			struct qrtr_control hello;
			bzero(&hello, sizeof(hello));
			hello.command = QRTR_HELLO;
			venice_qrtr_send(QRTR_HELLO, QRTR_CONTROL, 0xffffffffu, QRTR_CONTROL, &hello, (uint32_t)sizeof(hello));
			v_adsp.qrtr_hello_tx = true;
		}
		if (v_adsp.ch[VENICE_CH_IPCRTR].open && v_adsp.qrtr_hello_rx && !v_adsp.qrtr_lookup_tx) {
			struct qrtr_control lkp;
			bzero(&lkp, sizeof(lkp));
			lkp.command = QRTR_NEW_LOOKUP;
			lkp.words[0] = VENICE_QRTR_SVC_SERVREG;
			venice_qrtr_send(QRTR_NEW_LOOKUP, QRTR_CONTROL, 0xffffffffu, QRTR_CONTROL, &lkp, (uint32_t)sizeof(lkp));
			v_adsp.qrtr_lookup_tx = true;
		}
		if (v_adsp.ch[VENICE_CH_ADSP_APPS].open && !v_adsp.gpr_sent) {
			uint8_t gpkt[24];
			uint32_t w0 = VENICE_GPR_HDR_WORD0(sizeof(gpkt));
			uint32_t sp = VENICE_GPR_PORT_SPF_CORE;
			uint32_t dp = VENICE_GPR_PORT_APM;
			uint32_t tok = 0x302u;
			uint32_t op = VENICE_APM_CMD_GET_SPA_STATE;
			bzero(gpkt, sizeof(gpkt));
			memcpy(gpkt + 0u, &w0, 4u);
			gpkt[4] = VENICE_GPR_DOMAIN_ADSP;
			gpkt[5] = VENICE_GPR_DOMAIN_APPS;
			memcpy(gpkt + 8u, &sp, 4u);
			memcpy(gpkt + 12u, &dp, 4u);
			memcpy(gpkt + 16u, &tok, 4u);
			memcpy(gpkt + 20u, &op, 4u);
			if (venice_glink_send_data(&v_adsp.ch[VENICE_CH_ADSP_APPS], gpkt, (uint32_t)sizeof(gpkt))) {
				v_adsp.gpr_sent = true;
			}
		}
		if (v_adsp.ch[VENICE_CH_APR_SVC].open && !v_adsp.apr_sent) {
			struct apr_header ahdr;
			bzero(&ahdr, sizeof(ahdr));
			ahdr.field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD, sizeof(ahdr));
			ahdr.size = (uint16_t)sizeof(ahdr);
			ahdr.from_service = APR_SVC_ADSP_CORE;
			ahdr.from_domain = APR_DOMAIN_APPS;
			ahdr.to_service = APR_SVC_ADSP_CORE;
			ahdr.to_domain = APR_DOMAIN_ADSP;
			ahdr.token = 1u;
			ahdr.opcode = AVCS_CMD_ADSP_EVENT_GET_STATE;
			if (venice_glink_send_data(&v_adsp.ch[VENICE_CH_APR_SVC], &ahdr, (uint32_t)sizeof(ahdr))) {
				v_adsp.apr_sent = true;
			}
		}
		if (v_adsp.agreed && v_adsp.qrtr_hello_rx && v_adsp.qrtr_hello_tx &&
		    (v_adsp.gpr_rsp || v_adsp.apr_rsp)) {
			break;
		}
		delay_for_interval(1, NSEC_PER_MSEC);
	}

	tell("VENICE-ADSP: glink_probe agreed=%u broken=%u tx=%u rx=%u "
	    "ipcrtr=(open=%u,hello=%u/%u,node=%u,svcs=%u,servreg=%u) "
	    "adsp_apps=(open=%u,sent=%u,rsp=%u,op=0x%x,st=0x%x) "
	    "apr=(open=%u,rsp=%u,st=0x%x) others=%s,%s\n",
	    v_adsp.agreed ? 1u : 0u, v_adsp.broken ? 1u : 0u, v_adsp.tx_msgs, v_adsp.rx_msgs,
	    v_adsp.ch[VENICE_CH_IPCRTR].open ? 1u : 0u, v_adsp.qrtr_hello_tx ? 1u : 0u, v_adsp.qrtr_hello_rx ? 1u : 0u,
	    v_adsp.qrtr_peer_node, v_adsp.qrtr_svcs, v_adsp.qrtr_servreg ? 1u : 0u,
	    v_adsp.ch[VENICE_CH_ADSP_APPS].open ? 1u : 0u, v_adsp.gpr_sent ? 1u : 0u, v_adsp.gpr_rsp ? 1u : 0u,
	    v_adsp.gpr_rsp_op, v_adsp.gpr_apm_state,
	    v_adsp.ch[VENICE_CH_APR_SVC].open ? 1u : 0u, v_adsp.apr_rsp ? 1u : 0u, v_adsp.apr_state,
	    v_adsp.others[0][0] != '\0' ? v_adsp.others[0] : "-",
	    v_adsp.others[1][0] != '\0' ? v_adsp.others[1] : "-");
}

static void
venice_adsp_glink_probe(uint32_t our_tail, uint32_t our_head, uint32_t their_tail, uint32_t their_head,
    bool smp_in_ok, uint32_t smp_in_state, bool glink_items_ok)
{
	venice_adsp_glink_probe_ex(our_tail, our_head, their_tail, their_head,
	    smp_in_ok, smp_in_state, glink_items_ok, false);
}

static void
venice_adsp_teardown(bool irq_safe)
{
	if (__atomic_exchange_n(&v_adsp.tearing_down, 1u, __ATOMIC_ACQ_REL) != 0u) {
		return;
	}
	if (__atomic_exchange_n(&v_adsp.glink_active, 0u, __ATOMIC_ACQ_REL) != 0u) {
		for (uint32_t c = 0; c < VENICE_GLINK_CHANNELS; c++) {
			if (v_adsp.ch[c].asked || v_adsp.ch[c].open) {
				(void)venice_glink_say(GLINK_CLOSE, v_adsp.ch[c].ours, 0, NULL, 0);
				v_adsp.ch[c].asked = false;
				v_adsp.ch[c].acknowledged = false;
				v_adsp.ch[c].open = false;
			}
		}
		if (!irq_safe) {
			for (uint32_t ms = 0; ms < 5u && !v_adsp.broken; ms++) {
				venice_glink_pump();
				delay_for_interval(1, NSEC_PER_MSEC);
			}
		}
	}
	if (!irq_safe) {
		if (v_adsp.smem_map_va != 0) {
			venice_adsp_unmap(v_adsp.smem_map_va, v_adsp.smem_map_sz);
			v_adsp.smem_map_va = 0;
			v_adsp.smem_map_sz = 0;
			v_adsp.smem_va = NULL;
			v_adsp.smem_sz = 0;
		}
		if (v_adsp.ipcc_map_va != 0) {
			venice_adsp_unmap(v_adsp.ipcc_map_va, v_adsp.ipcc_map_sz);
			v_adsp.ipcc_map_va = 0;
			v_adsp.ipcc_map_sz = 0;
			v_adsp.ipcc_va = 0;
			v_adsp.ipcc_sz = 0;
		}
	}
}

#define VENICE_ADSP_MEM_MAX_FILE        0x05c00000u

static bool
venice_adsp_has_dotdot(const char *s)
{
	if (s == NULL) {
		return true;
	}
	for (size_t i = 0; s[i] != '\0'; i++) {
		if (s[i] == '.' && s[i + 1] == '.') {
			return true;
		}
	}
	return false;
}

static const uint8_t *
venice_adsp_root_file_rw(const char *dir, const char *name, bool read_bytes,
    uint64_t *size_out, bool *owned_out)
{
	char path[160];
	vnode_t vp = NULLVP;
	struct vnode_attr attr;
	vm_offset_t buf = 0;
	int resid = 0;
	vfs_context_t ctx;

	*size_out = 0;
	*owned_out = false;
	if (rootvnode == NULLVP || name == NULL || dir == NULL) {
		return NULL;
	}
	while (*dir == '/') {
		dir++;
	}
	if (*dir == '\0' || venice_adsp_has_dotdot(dir) || venice_adsp_has_dotdot(name)) {
		return NULL;
	}
	int written = snprintf(path, sizeof(path), "/%s/%s", dir, name);
	if (written <= 0 || (size_t)written >= sizeof(path)) {
		return NULL;
	}
	ctx = vfs_context_kernel();
	if (vnode_lookup(path, 0, &vp, ctx) != 0 || vp == NULLVP) {
		return NULL;
	}
	VATTR_INIT(&attr);
	VATTR_WANTED(&attr, va_data_size);
	if (vnode_getattr(vp, &attr, ctx) != 0 || attr.va_data_size == 0 ||
	    attr.va_data_size > VENICE_ADSP_MEM_MAX_FILE) {
		vnode_put(vp);
		return NULL;
	}
	if (!read_bytes) {
		vnode_put(vp);
		*size_out = attr.va_data_size;
		return (const uint8_t *)(uintptr_t)1u;
	}
	if (kmem_alloc(kernel_map, &buf, (vm_size_t)attr.va_data_size, KMA_DATA | KMA_ZERO,
	    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		vnode_put(vp);
		return NULL;
	}
	if (vn_rdwr(UIO_READ, vp, (char *)buf, (int)attr.va_data_size, 0, UIO_SYSSPACE, 0,
	    vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx)) != 0 || resid != 0) {
		kmem_free(kernel_map, buf, (vm_size_t)attr.va_data_size);
		vnode_put(vp);
		return NULL;
	}
	vnode_put(vp);
	*size_out = attr.va_data_size;
	*owned_out = true;
	return (const uint8_t *)buf;
}

static const uint8_t *
venice_adsp_fw_resolve(const struct hakios_board *board, const char *name, bool read_bytes,
    uint64_t *size_out, bool *owned_out, const char **src_out)
{
	char custom_fw[96];
	uint64_t sz = 0;
	bool owned = false;
	const uint8_t *data;

	*size_out = 0;
	*owned_out = false;
	if (src_out != NULL) {
		*src_out = "none";
	}
	if (name == NULL || name[0] == '\0') {
		return NULL;
	}

	bzero(custom_fw, sizeof(custom_fw));
	if (PE_parse_boot_argn("adsp_fw", custom_fw, sizeof(custom_fw)) && custom_fw[0] != '\0') {
		const char *cdir = custom_fw;
		while (*cdir == '/') {
			cdir++;
		}
		if (*cdir != '\0') {
			data = hakios_image_file(cdir, name, &sz, NULL);
			if (data != NULL && sz != 0u) {
				*size_out = sz;
				if (src_out != NULL) *src_out = "mdev_custom";
				return data;
			}
			data = venice_adsp_root_file_rw(cdir, name, read_bytes, &sz, &owned);
			if (data != NULL && sz != 0u) {
				*size_out = sz;
				*owned_out = owned;
				if (src_out != NULL) *src_out = "root_custom";
				return data;
			}
		}
	}

	static const struct {
		const char *dir;
		const char *tag;
	} mdev_dirs[] = {
		{ "fw", "mdev_fw" },
		{ "adsp", "mdev_adsp" },
		{ "firmware", "mdev_firmware" },
	};
	for (uint32_t i = 0; i < (uint32_t)(sizeof(mdev_dirs) / sizeof(mdev_dirs[0])); i++) {
		data = hakios_image_file(mdev_dirs[i].dir, name, &sz, NULL);
		if (data != NULL && sz != 0u) {
			*size_out = sz;
			if (src_out != NULL) *src_out = mdev_dirs[i].tag;
			return data;
		}
	}

	if (board != NULL && board->adsp.firmware != NULL && board->adsp.firmware[0] != '\0') {
		data = venice_adsp_root_file_rw(board->adsp.firmware, name, read_bytes, &sz, &owned);
		if (data != NULL && sz != 0u) {
			*size_out = sz;
			*owned_out = owned;
			if (src_out != NULL) *src_out = "root_board";
			return data;
		}
	}

	static const struct {
		const char *dir;
		const char *tag;
	} root_dirs[] = {
		{ "/dev/ufs5_rw/fw", "ufs5_rw_fw" },
		{ "/dev/ufs5_rw/Data/fw", "ufs5_rw_data_fw" },
		{ "fw", "root_fw" },
		{ "adsp", "root_adsp" },
		{ "hakios/fw", "root_hakios_fw" },
		{ "vendor/firmware_mnt/image", "root_vendor_mnt" },
		{ "vendor/firmware/image", "root_vendor_img" },
		{ "vendor/firmware", "root_vendor" },
	};
	for (uint32_t i = 0; i < (uint32_t)(sizeof(root_dirs) / sizeof(root_dirs[0])); i++) {
		data = venice_adsp_root_file_rw(root_dirs[i].dir, name, read_bytes, &sz, &owned);
		if (data != NULL && sz != 0u) {
			*size_out = sz;
			*owned_out = owned;
			if (src_out != NULL) *src_out = root_dirs[i].tag;
			return data;
		}
	}

	return NULL;
}

static uint64_t
venice_adsp_probe_fw_size(const struct hakios_board *board, const char *name, const char **src_out)
{
	uint64_t sz = 0;
	bool owned = false;
	(void)venice_adsp_fw_resolve(board, name, false, &sz, &owned, src_out);
	return sz;
}

static void
venice_adsp_pas_and_fw_probe(const struct hakios_board *board)
{
	uint64_t ans = 0;
	int init_ok = 0, mem_ok = 0, auth_ok = 0, shut_ok = 0, dtb_ok = 0;

	if (hakios_scm_call(SCM_FAST | SCM_64 | SCM_SIP | SCM_IS_CALL_AVAILABLE,
	    SCM_ONE_VALUE, SCM_64 | SCM_SIP | SCM_PAS_INIT_IMAGE, 0, 0, &ans) == 0 && ans != 0) {
		init_ok = 1;
	}
	ans = 0;
	if (hakios_scm_call(SCM_FAST | SCM_64 | SCM_SIP | SCM_IS_CALL_AVAILABLE,
	    SCM_ONE_VALUE, SCM_64 | SCM_SIP | SCM_PAS_MEM_SETUP, 0, 0, &ans) == 0 && ans != 0) {
		mem_ok = 1;
	}
	ans = 0;
	if (hakios_scm_call(SCM_FAST | SCM_64 | SCM_SIP | SCM_IS_CALL_AVAILABLE,
	    SCM_ONE_VALUE, SCM_64 | SCM_SIP | SCM_PAS_AUTH_AND_RESET, 0, 0, &ans) == 0 && ans != 0) {
		auth_ok = 1;
	}
	ans = 0;
	if (hakios_scm_call(SCM_FAST | SCM_64 | SCM_SIP | SCM_IS_CALL_AVAILABLE,
	    SCM_ONE_VALUE, SCM_64 | SCM_SIP | SCM_PAS_SHUTDOWN, 0, 0, &ans) == 0 && ans != 0) {
		shut_ok = 1;
	}
	ans = 0;
	if (hakios_scm_call(SCM_FAST | SCM_64 | SCM_SIP | SCM_PAS_IS_SUPPORTED,
	    SCM_ONE_VALUE, VENICE_PAS_AUDIO_DTB_ID, 0, 0, &ans) == 0 && ans != 0) {
		dtb_ok = 1;
	}

	const char *mdt_src = "none", *dtb_src = "none", *mbn_src = "none";
	uint64_t mdt_sz = venice_adsp_probe_fw_size(board, "adsp.mdt", &mdt_src);
	uint64_t dtb_sz = venice_adsp_probe_fw_size(board, "adsp_dtb.mdt", &dtb_src);
	uint64_t mbn_sz = venice_adsp_probe_fw_size(board, "adsp.mbn", &mbn_src);
	const char *fw_src = strcmp(mdt_src, "none") != 0 ? mdt_src :
	    (strcmp(dtb_src, "none") != 0 ? dtb_src : mbn_src);

	tell("VENICE-ADSP: pas_cap=(init=%d,mem=%d,auth=%d,shut=%d,dtb36=%d) fw=(adsp_mdt=%llu,adsp_dtb=%llu,adsp_mbn=%llu,src=%s)\n",
	    init_ok, mem_ok, auth_ok, shut_ok, dtb_ok, mdt_sz, dtb_sz, mbn_sz, fw_src);
}

static void
venice_adsp_smem_discover(const struct hakios_smem *sm, const struct smem_table *toc,
    bool toc_ok, uint32_t part_off, uint32_t cacheline)
{
	char items_str[160];
	char toc_str[160];
	size_t ipos = 0, tpos = 0;

	items_str[0] = '-';
	items_str[1] = '\0';
	toc_str[0] = '-';
	toc_str[1] = '\0';

	if (sm->at != NULL && part_off != 0) {
		static struct smem_item found[64];
		uint32_t cnt = hakios_smem_items(sm, part_off, cacheline, found, 64);

		for (uint32_t i = 0; i < cnt && i < 12u; i++) {
			int w = snprintf(items_str + ipos, sizeof(items_str) - ipos, "%s%u:%u",
			    i == 0 ? "" : ",", found[i].item, found[i].size);
			if (w <= 0) {
				break;
			}
			ipos += (size_t)w < sizeof(items_str) - ipos ? (size_t)w : sizeof(items_str) - ipos - 1u;
			if (ipos + 4u >= sizeof(items_str)) {
				break;
			}
		}
	}
	if (sm->at != NULL && toc_ok && toc->count <= SMEM_MOST_PARTITIONS) {
		uint32_t logged_cnt = 0;

		for (uint32_t i = 0; i < toc->count && logged_cnt < 8u; i++) {
			struct smem_table_entry te;
			uint64_t off = (uint64_t)(sm->size - SMEM_TABLE_SIZE) + sizeof(*toc) + (uint64_t)i * sizeof(te);

			bzero(&te, sizeof(te));
			if (!hakios_smem_peek(sm, off, &te, sizeof(te)) || te.size == 0) {
				continue;
			}
			int w = snprintf(toc_str + tpos, sizeof(toc_str) - tpos, "%s%u-%u:0x%x",
			    logged_cnt == 0 ? "" : ",", te.host0, te.host1, te.offset);
			logged_cnt++;
			if (w <= 0) {
				break;
			}
			tpos += (size_t)w < sizeof(toc_str) - tpos ? (size_t)w : sizeof(toc_str) - tpos - 1u;
			if (tpos + 4u >= sizeof(toc_str)) {
				break;
			}
		}
	}

	tell("VENICE-ADSP: smem_map prt_items=[%s] toc=[%s]\n", items_str, toc_str);
}

static inline bool
venice_adsp_tlmm_apps_owned(uint32_t ctl)
{
	if ((ctl & VENICE_ADSP_TLMM_CFG_EGPIO_PRES) == 0u) {
		return true;
	}
	return (ctl & VENICE_ADSP_TLMM_CFG_EGPIO_EN) != 0u;
}

static inline uint32_t
venice_adsp_tlmm_cfg(uint32_t orig_ctl, uint32_t func, bool oe)
{
	uint32_t val = (orig_ctl & ~VENICE_ADSP_TLMM_CFG_LOW_MASK) | VENICE_ADSP_TLMM_PULL_UP | ((func & 0xfu) << 2);

	if (oe) {
		val |= VENICE_ADSP_TLMM_CFG_OE;
	}
	if ((orig_ctl & VENICE_ADSP_TLMM_CFG_EGPIO_PRES) != 0u) {
		val |= VENICE_ADSP_TLMM_CFG_EGPIO_EN;
	}
	return val;
}

static inline bool
venice_adsp_wait_mask(vm_offset_t reg, uint32_t mask, uint32_t expect, uint32_t timeout_us)
{
	for (uint32_t waited = 0; waited <= timeout_us; waited += 10u) {
		if ((rd(reg) & mask) == expect) {
			return true;
		}
		if (waited >= timeout_us) {
			break;
		}
		spin_us(10u);
	}
	return false;
}

struct venice_adsp_i2c3_save {
	vm_offset_t gcc_va;
	vm_offset_t tlmm_va;
	bool        vote_modified;
	uint32_t    orig_vote;
	bool        rcg_modified;
	uint32_t    orig_cmd_rcgr, orig_cfg_rcgr, orig_m, orig_n, orig_d;
	bool        tlmm_saved;
	bool        tlmm_io_written;
	uint32_t    ctl44, io44, ctl45, io45;
	vm_offset_t rst_va[2];
	uint32_t    rst_orig_ctl[2];
	uint32_t    rst_orig_io[2];
	bool        rst_driven;
};

static void
venice_adsp_rst_drive_high(struct venice_adsp_i2c3_save *sv)
{
	for (unsigned i = 0; i < 2u; i++) {
		vm_offset_t va = sv->rst_va[i];
		uint32_t orig_ctl = sv->rst_orig_ctl[i];
		if (va == 0) {
			continue;
		}
		if ((orig_ctl & VENICE_ADSP_TLMM_CFG_EGPIO_PRES) != 0u &&
		    (orig_ctl & VENICE_ADSP_TLMM_CFG_EGPIO_EN) == 0u) {
			wr(va + VENICE_ADSP_TLMM_CTL_OFF,
			    (orig_ctl & ~VENICE_ADSP_TLMM_CFG_OE) | VENICE_ADSP_TLMM_CFG_EGPIO_EN);
		}
		wr(va + VENICE_ADSP_TLMM_IO_OFF, VENICE_ADSP_TLMM_IO_OUT);
		wr(va + VENICE_ADSP_TLMM_CTL_OFF,
		    venice_adsp_tlmm_cfg(orig_ctl, VENICE_ADSP_TLMM_FUNC_GPIO, true));
	}
	sv->rst_driven = true;
}

static void
venice_adsp_i2c3_restore(struct venice_adsp_i2c3_save *sv)
{
	if (sv->rst_driven) {
		for (unsigned i = 0; i < 2u; i++) {
			vm_offset_t va = sv->rst_va[i];
			uint32_t orig_ctl = sv->rst_orig_ctl[i];
			uint32_t orig_io = sv->rst_orig_io[i];
			if (va == 0) {
				continue;
			}
			if ((orig_ctl & VENICE_ADSP_TLMM_CFG_OE) != 0u) {
				wr(va + VENICE_ADSP_TLMM_IO_OFF, orig_io);
				wr(va + VENICE_ADSP_TLMM_CTL_OFF, orig_ctl);
			} else {
				bool remote_egpio = (orig_ctl & VENICE_ADSP_TLMM_CFG_EGPIO_PRES) != 0u &&
				    (orig_ctl & VENICE_ADSP_TLMM_CFG_EGPIO_EN) == 0u;
				if (remote_egpio) {
					wr(va + VENICE_ADSP_TLMM_CTL_OFF,
					    (orig_ctl & ~VENICE_ADSP_TLMM_CFG_OE) | VENICE_ADSP_TLMM_CFG_EGPIO_EN);
				} else {
					wr(va + VENICE_ADSP_TLMM_CTL_OFF, orig_ctl);
				}
				wr(va + VENICE_ADSP_TLMM_IO_OFF, orig_io);
				if (remote_egpio) {
					wr(va + VENICE_ADSP_TLMM_CTL_OFF, orig_ctl);
				}
			}
		}
		sv->rst_driven = false;
	}
	if (sv->tlmm_va != 0 && sv->tlmm_saved) {
		wr(sv->tlmm_va + VENICE_ADSP_GPIO44_OFF + VENICE_ADSP_TLMM_CTL_OFF, sv->ctl44);
		wr(sv->tlmm_va + VENICE_ADSP_GPIO45_OFF + VENICE_ADSP_TLMM_CTL_OFF, sv->ctl45);
		if (sv->tlmm_io_written) {
			wr(sv->tlmm_va + VENICE_ADSP_GPIO44_OFF + VENICE_ADSP_TLMM_IO_OFF, sv->io44);
			wr(sv->tlmm_va + VENICE_ADSP_GPIO45_OFF + VENICE_ADSP_TLMM_IO_OFF, sv->io45);
			sv->tlmm_io_written = false;
		}
		sv->tlmm_saved = false;
	}
	if (sv->gcc_va != 0) {
		if (sv->rcg_modified) {
			wr(sv->gcc_va + VENICE_ADSP_GCC_S3_CFG_RCGR, sv->orig_cfg_rcgr);
			wr(sv->gcc_va + VENICE_ADSP_GCC_S3_M, sv->orig_m);
			wr(sv->gcc_va + VENICE_ADSP_GCC_S3_N, sv->orig_n);
			wr(sv->gcc_va + VENICE_ADSP_GCC_S3_D, sv->orig_d);
			wr(sv->gcc_va + VENICE_ADSP_GCC_S3_CMD_RCGR,
			    (sv->orig_cmd_rcgr & ~VENICE_ADSP_GCC_RCG_ROOT_OFF) | VENICE_ADSP_GCC_RCG_UPDATE);
			(void)venice_adsp_wait_mask(sv->gcc_va + VENICE_ADSP_GCC_S3_CMD_RCGR,
			    VENICE_ADSP_GCC_RCG_UPDATE, 0u, VENICE_ADSP_GCC_WAIT_US);
			sv->rcg_modified = false;
		}
		if (sv->vote_modified) {
			wr(sv->gcc_va + VENICE_ADSP_GCC_VOTE_REG, sv->orig_vote);
			sv->vote_modified = false;
		}
	}
}

static inline void
venice_adsp_bb_sda(struct venice_adsp_i2c3_save *sv, bool high)
{
	if (!high) {
		wr(sv->tlmm_va + VENICE_ADSP_GPIO44_OFF + VENICE_ADSP_TLMM_IO_OFF, 0u);
		sv->tlmm_io_written = true;
		wr(sv->tlmm_va + VENICE_ADSP_GPIO44_OFF + VENICE_ADSP_TLMM_CTL_OFF,
		    venice_adsp_tlmm_cfg(sv->ctl44, VENICE_ADSP_TLMM_FUNC_GPIO, true));
	} else {
		wr(sv->tlmm_va + VENICE_ADSP_GPIO44_OFF + VENICE_ADSP_TLMM_CTL_OFF,
		    venice_adsp_tlmm_cfg(sv->ctl44, VENICE_ADSP_TLMM_FUNC_GPIO, false));
	}
}

static inline bool
venice_adsp_bb_sda_in(const struct venice_adsp_i2c3_save *sv)
{
	return (rd(sv->tlmm_va + VENICE_ADSP_GPIO44_OFF + VENICE_ADSP_TLMM_IO_OFF) & VENICE_ADSP_TLMM_IO_IN) != 0u;
}

static inline void
venice_adsp_bb_scl_low(struct venice_adsp_i2c3_save *sv)
{
	wr(sv->tlmm_va + VENICE_ADSP_GPIO45_OFF + VENICE_ADSP_TLMM_IO_OFF, 0u);
	sv->tlmm_io_written = true;
	wr(sv->tlmm_va + VENICE_ADSP_GPIO45_OFF + VENICE_ADSP_TLMM_CTL_OFF,
	    venice_adsp_tlmm_cfg(sv->ctl45, VENICE_ADSP_TLMM_FUNC_GPIO, true));
}

static inline bool
venice_adsp_bb_scl_high(struct venice_adsp_i2c3_save *sv)
{
	uint64_t deadline = now_us() + VENICE_ADSP_BB_SCL_WAIT_US;

	wr(sv->tlmm_va + VENICE_ADSP_GPIO45_OFF + VENICE_ADSP_TLMM_CTL_OFF,
	    venice_adsp_tlmm_cfg(sv->ctl45, VENICE_ADSP_TLMM_FUNC_GPIO, false));
	for (;;) {
		if ((rd(sv->tlmm_va + VENICE_ADSP_GPIO45_OFF + VENICE_ADSP_TLMM_IO_OFF) & VENICE_ADSP_TLMM_IO_IN) != 0u) {
			return true;
		}
		if (now_us() >= deadline) {
			return false;
		}
		spin_us(2u);
	}
}

static inline bool
venice_adsp_bb_start(struct venice_adsp_i2c3_save *sv)
{
	venice_adsp_bb_sda(sv, true);
	if (!venice_adsp_bb_scl_high(sv)) {
		return false;
	}
	spin_us(VENICE_ADSP_BB_HALF_US);
	if (!venice_adsp_bb_sda_in(sv)) {
		return false;
	}
	venice_adsp_bb_sda(sv, false);
	spin_us(VENICE_ADSP_BB_HALF_US);
	venice_adsp_bb_scl_low(sv);
	return true;
}

static inline void
venice_adsp_bb_stop(struct venice_adsp_i2c3_save *sv)
{
	venice_adsp_bb_sda(sv, false);
	spin_us(VENICE_ADSP_BB_HALF_US);
	if (!venice_adsp_bb_scl_high(sv)) {
		venice_adsp_bb_sda(sv, true);
		return;
	}
	spin_us(VENICE_ADSP_BB_HALF_US);
	venice_adsp_bb_sda(sv, true);
	spin_us(VENICE_ADSP_BB_HALF_US);
}

static inline bool
venice_adsp_bb_tx(struct venice_adsp_i2c3_save *sv, uint8_t byte, bool *acked)
{
	for (int bit = 7; bit >= 0; bit--) {
		venice_adsp_bb_sda(sv, ((byte >> bit) & 1u) != 0u);
		spin_us(VENICE_ADSP_BB_HALF_US);
		if (!venice_adsp_bb_scl_high(sv)) {
			return false;
		}
		spin_us(VENICE_ADSP_BB_HALF_US);
		venice_adsp_bb_scl_low(sv);
	}
	venice_adsp_bb_sda(sv, true);
	spin_us(VENICE_ADSP_BB_HALF_US);
	if (!venice_adsp_bb_scl_high(sv)) {
		return false;
	}
	*acked = !venice_adsp_bb_sda_in(sv);
	spin_us(VENICE_ADSP_BB_HALF_US);
	venice_adsp_bb_scl_low(sv);
	return true;
}

static inline bool
venice_adsp_bb_rx(struct venice_adsp_i2c3_save *sv, bool send_ack, uint8_t *out)
{
	uint8_t v = 0;

	venice_adsp_bb_sda(sv, true);
	for (int bit = 7; bit >= 0; bit--) {
		spin_us(VENICE_ADSP_BB_HALF_US);
		if (!venice_adsp_bb_scl_high(sv)) {
			return false;
		}
		if (venice_adsp_bb_sda_in(sv)) {
			v |= (uint8_t)(1u << bit);
		}
		spin_us(VENICE_ADSP_BB_HALF_US);
		venice_adsp_bb_scl_low(sv);
	}
	venice_adsp_bb_sda(sv, !send_ack);
	spin_us(VENICE_ADSP_BB_HALF_US);
	if (!venice_adsp_bb_scl_high(sv)) {
		return false;
	}
	spin_us(VENICE_ADSP_BB_HALF_US);
	venice_adsp_bb_scl_low(sv);
	venice_adsp_bb_sda(sv, true);
	*out = v;
	return true;
}

static const char *
venice_adsp_bb_read_reg32(struct venice_adsp_i2c3_save *sv, uint8_t addr, uint32_t reg, uint32_t *val_out)
{
	uint8_t addr_be[4] = {
		(uint8_t)(reg >> 24), (uint8_t)(reg >> 16), (uint8_t)(reg >> 8), (uint8_t)(reg & 0xffu)
	};
	uint8_t val_be[4] = { 0, 0, 0, 0 };
	bool ack = false;
	const char *err = NULL;

	if (!venice_adsp_bb_start(sv)) {
		err = "bus_busy";
		goto out;
	}
	if (!venice_adsp_bb_tx(sv, (uint8_t)(addr << 1), &ack)) {
		err = "scl_tmo";
		goto out;
	}
	if (!ack) {
		err = "nack";
		goto out;
	}
	for (uint32_t i = 0; i < 4u; i++) {
		if (!venice_adsp_bb_tx(sv, addr_be[i], &ack)) {
			err = "scl_tmo";
			goto out;
		}
		if (!ack) {
			err = "d_nack";
			goto out;
		}
	}
	if (!venice_adsp_bb_start(sv)) {
		err = "sr_busy";
		goto out;
	}
	if (!venice_adsp_bb_tx(sv, (uint8_t)((addr << 1) | 1u), &ack)) {
		err = "scl_tmo";
		goto out;
	}
	if (!ack) {
		err = "nack";
		goto out;
	}
	for (uint32_t i = 0; i < 4u; i++) {
		if (!venice_adsp_bb_rx(sv, i < 3u, &val_be[i])) {
			err = "scl_tmo";
			goto out;
		}
	}
	*val_out = ((uint32_t)val_be[0] << 24) | ((uint32_t)val_be[1] << 16) |
	    ((uint32_t)val_be[2] << 8) | (uint32_t)val_be[3];

out:
	venice_adsp_bb_stop(sv);
	return err;
}

static __attribute__((noinline)) const char *
venice_adsp_cs35l43_read32(struct hakios_geni_i2c *i2c, struct venice_adsp_i2c3_save *sv,
    bool use_bb, uint8_t addr, uint32_t reg, uint32_t *val_out)
{
	if (use_bb) {
		return venice_adsp_bb_read_reg32(sv, addr, reg, val_out);
	}
	uint8_t addr_be[4] = {
		(uint8_t)(reg >> 24), (uint8_t)(reg >> 16), (uint8_t)(reg >> 8), (uint8_t)(reg & 0xffu)
	};
	uint8_t val_be[4] = { 0, 0, 0, 0 };
	struct hakios_geni_i2c_msg msgs[2] = {
		{ addr, false, addr_be, 4u },
		{ addr, true,  val_be,  4u }
	};
	const char *err = hakios_geni_i2c_transfer(i2c, msgs, 2u);
	if (err != NULL) {
		if (strcmp(err, GENI_I2C_SAYS_ADDR_NACK) == 0) {
			return "nack";
		}
		if (strcmp(err, GENI_I2C_SAYS_DATA_NACK) == 0) {
			return "d_nack";
		}
		return "i2c_err";
	}
	*val_out = ((uint32_t)val_be[0] << 24) | ((uint32_t)val_be[1] << 16) |
	    ((uint32_t)val_be[2] << 8) | (uint32_t)val_be[3];
	return NULL;
}

static const char *
venice_adsp_bb_write_reg32(struct venice_adsp_i2c3_save *sv, uint8_t addr, uint32_t reg, uint32_t val)
{
	uint8_t buf[8] = {
		(uint8_t)(reg >> 24), (uint8_t)(reg >> 16), (uint8_t)(reg >> 8), (uint8_t)(reg & 0xffu),
		(uint8_t)(val >> 24), (uint8_t)(val >> 16), (uint8_t)(val >> 8), (uint8_t)(val & 0xffu)
	};
	bool ack = false;
	const char *err = NULL;

	if (!venice_adsp_bb_start(sv)) {
		err = "bus_busy";
		goto out;
	}
	if (!venice_adsp_bb_tx(sv, (uint8_t)(addr << 1), &ack)) {
		err = "scl_tmo";
		goto out;
	}
	if (!ack) {
		err = "nack";
		goto out;
	}
	for (uint32_t i = 0; i < 8u; i++) {
		if (!venice_adsp_bb_tx(sv, buf[i], &ack)) {
			err = "scl_tmo";
			goto out;
		}
		if (!ack) {
			err = "d_nack";
			goto out;
		}
	}
out:
	venice_adsp_bb_stop(sv);
	return err;
}

static __attribute__((noinline)) const char *
venice_adsp_cs35l43_write32(struct hakios_geni_i2c *i2c, struct venice_adsp_i2c3_save *sv,
    bool use_bb, uint8_t addr, uint32_t reg, uint32_t val)
{
	if (use_bb) {
		return venice_adsp_bb_write_reg32(sv, addr, reg, val);
	}
	uint8_t buf[8] = {
		(uint8_t)(reg >> 24), (uint8_t)(reg >> 16), (uint8_t)(reg >> 8), (uint8_t)(reg & 0xffu),
		(uint8_t)(val >> 24), (uint8_t)(val >> 16), (uint8_t)(val >> 8), (uint8_t)(val & 0xffu)
	};
	struct hakios_geni_i2c_msg msg = { addr, false, buf, 8u };
	const char *err = hakios_geni_i2c_transfer(i2c, &msg, 1u);
	if (err != NULL) {
		if (strcmp(err, GENI_I2C_SAYS_ADDR_NACK) == 0) {
			return "nack";
		}
		if (strcmp(err, GENI_I2C_SAYS_DATA_NACK) == 0) {
			return "d_nack";
		}
		return "i2c_err";
	}
	return NULL;
}

static __attribute__((noinline)) const char *
venice_adsp_cs35l43_rmw32(struct hakios_geni_i2c *i2c, struct venice_adsp_i2c3_save *sv,
    bool use_bb, uint8_t addr, uint32_t reg, uint32_t mask, uint32_t val)
{
	uint32_t cur = 0u;
	const char *err = venice_adsp_cs35l43_read32(i2c, sv, use_bb, addr, reg, &cur);
	if (err != NULL) {
		return err;
	}
	uint32_t next = (cur & ~mask) | (val & mask);
	return venice_adsp_cs35l43_write32(i2c, sv, use_bb, addr, reg, next);
}

struct venice_adsp_i2c3_session {
	bool open;
	bool use_bb;
	const char *mode_str;
	vm_offset_t tlmm_map_va, rst_t_map_va, rst_b_map_va;
	vm_offset_t gcc_map_va, qup_map_va, se_map_va;
	uint32_t tlmm_map_sz, rst_t_map_sz, rst_b_map_sz;
	uint32_t gcc_map_sz, qup_map_sz, se_map_sz;
	struct venice_adsp_i2c3_save sv;
	struct hakios_geni_i2c i2c;
};

static void
venice_adsp_i2c3_close(struct venice_adsp_i2c3_session *s, bool quiesce)
{
	if (!s->open) {
		return;
	}
	if (!s->use_bb && s->i2c.se.base != 0) {
		hakios_geni_i2c_release(&s->i2c);
	}
	venice_adsp_i2c3_restore(&s->sv);
	if (!quiesce) {
		venice_adsp_unmap(s->se_map_va, s->se_map_sz);
		venice_adsp_unmap(s->qup_map_va, s->qup_map_sz);
		venice_adsp_unmap(s->gcc_map_va, s->gcc_map_sz);
		venice_adsp_unmap(s->rst_b_map_va, s->rst_b_map_sz);
		venice_adsp_unmap(s->rst_t_map_va, s->rst_t_map_sz);
		venice_adsp_unmap(s->tlmm_map_va, s->tlmm_map_sz);
	}
	bzero(s, sizeof(*s));
}

static __attribute__((noinline, minsize)) bool
venice_adsp_i2c3_open(struct venice_adsp_i2c3_session *s, bool do_rst,
    uint32_t *rst_top_out, uint32_t *rst_bot_out,
    uint32_t *rst_top_post_out, uint32_t *rst_bot_post_out, const char **skip_out)
{
	bzero(s, sizeof(*s));
	s->mode_str = "none";
	*skip_out = NULL;
	*rst_top_out = 0u;
	*rst_bot_out = 0u;
	*rst_top_post_out = 0u;
	*rst_bot_post_out = 0u;

	vm_offset_t tlmm_va = venice_adsp_map_unmappable(VENICE_ADSP_TLMM_I2C3_PHYS, VENICE_ADSP_TLMM_I2C3_SIZE,
	    VM_WIMG_IO, &s->tlmm_map_va, &s->tlmm_map_sz);
	vm_offset_t rst_t_va = venice_adsp_map_unmappable(VENICE_ADSP_TLMM_RST_TOP_PHYS, 8u,
	    VM_WIMG_IO, &s->rst_t_map_va, &s->rst_t_map_sz);
	vm_offset_t rst_b_va = venice_adsp_map_unmappable(VENICE_ADSP_TLMM_RST_BOT_PHYS, 8u,
	    VM_WIMG_IO, &s->rst_b_map_va, &s->rst_b_map_sz);

	uint32_t orig_ctl142 = 0xffffffffu, orig_io142 = 0xffffffffu;
	uint32_t orig_ctl159 = 0xffffffffu, orig_io159 = 0xffffffffu;
	uint32_t rst_top = 0u, rst_bot = 0u;
	if (rst_t_va != 0) {
		orig_ctl142 = rd(rst_t_va + VENICE_ADSP_TLMM_CTL_OFF);
		orig_io142 = rd(rst_t_va + VENICE_ADSP_TLMM_IO_OFF);
		rst_top = (orig_io142 != 0xffffffffu && (orig_io142 & VENICE_ADSP_TLMM_IO_IN) != 0u) ? 1u : 0u;
		if (!do_rst) {
			venice_adsp_unmap(s->rst_t_map_va, s->rst_t_map_sz);
			s->rst_t_map_va = 0;
			s->rst_t_map_sz = 0;
			rst_t_va = 0;
		}
	}
	if (rst_b_va != 0) {
		orig_ctl159 = rd(rst_b_va + VENICE_ADSP_TLMM_CTL_OFF);
		orig_io159 = rd(rst_b_va + VENICE_ADSP_TLMM_IO_OFF);
		rst_bot = (orig_io159 != 0xffffffffu && (orig_io159 & VENICE_ADSP_TLMM_IO_IN) != 0u) ? 1u : 0u;
		if (!do_rst) {
			venice_adsp_unmap(s->rst_b_map_va, s->rst_b_map_sz);
			s->rst_b_map_va = 0;
			s->rst_b_map_sz = 0;
			rst_b_va = 0;
		}
	}
	*rst_top_out = rst_top;
	*rst_bot_out = rst_bot;
	*rst_top_post_out = rst_top;
	*rst_bot_post_out = rst_bot;

	if (do_rst && (rst_t_va == 0 || rst_b_va == 0 || orig_ctl142 == 0xffffffffu || orig_ctl159 == 0xffffffffu)) {
		venice_adsp_unmap(s->rst_b_map_va, s->rst_b_map_sz);
		venice_adsp_unmap(s->rst_t_map_va, s->rst_t_map_sz);
		venice_adsp_unmap(s->tlmm_map_va, s->tlmm_map_sz);
		*skip_out = "rst_map_fail";
		return false;
	}
	if (tlmm_va == 0) {
		venice_adsp_unmap(s->rst_b_map_va, s->rst_b_map_sz);
		venice_adsp_unmap(s->rst_t_map_va, s->rst_t_map_sz);
		*skip_out = "tlmm_map_fail";
		return false;
	}

	s->sv.tlmm_va = tlmm_va;
	s->sv.rst_va[0] = rst_t_va;
	s->sv.rst_va[1] = rst_b_va;
	s->sv.rst_orig_ctl[0] = orig_ctl142;
	s->sv.rst_orig_io[0] = orig_io142;
	s->sv.rst_orig_ctl[1] = orig_ctl159;
	s->sv.rst_orig_io[1] = orig_io159;
	s->sv.ctl44 = rd(tlmm_va + VENICE_ADSP_GPIO44_OFF + VENICE_ADSP_TLMM_CTL_OFF);
	s->sv.io44 = rd(tlmm_va + VENICE_ADSP_GPIO44_OFF + VENICE_ADSP_TLMM_IO_OFF);
	s->sv.ctl45 = rd(tlmm_va + VENICE_ADSP_GPIO45_OFF + VENICE_ADSP_TLMM_CTL_OFF);
	s->sv.io45 = rd(tlmm_va + VENICE_ADSP_GPIO45_OFF + VENICE_ADSP_TLMM_IO_OFF);
	s->sv.tlmm_saved = true;

	if (s->sv.ctl44 == 0xffffffffu || s->sv.ctl45 == 0xffffffffu ||
	    !venice_adsp_tlmm_apps_owned(s->sv.ctl44) || !venice_adsp_tlmm_apps_owned(s->sv.ctl45)) {
		venice_adsp_unmap(s->rst_b_map_va, s->rst_b_map_sz);
		venice_adsp_unmap(s->rst_t_map_va, s->rst_t_map_sz);
		venice_adsp_unmap(s->tlmm_map_va, s->tlmm_map_sz);
		*skip_out = "tlmm_remote";
		return false;
	}

	vm_offset_t gcc_va = venice_adsp_map_unmappable(VENICE_ADSP_GCC_PHYS, VENICE_ADSP_GCC_SIZE,
	    VM_WIMG_IO, &s->gcc_map_va, &s->gcc_map_sz);
	vm_offset_t qup_va = venice_adsp_map_unmappable(VENICE_ADSP_QUP1_COMMON_PHYS, VENICE_ADSP_QUP1_COMMON_SIZE,
	    VM_WIMG_IO, &s->qup_map_va, &s->qup_map_sz);
	vm_offset_t se_va = venice_adsp_map_unmappable(VENICE_ADSP_I2C3_SE_PHYS, VENICE_ADSP_I2C3_SE_SIZE,
	    VM_WIMG_IO, &s->se_map_va, &s->se_map_sz);

	if (gcc_va == 0 || se_va == 0) {
		*skip_out = "mmio_map_fail";
		goto fail;
	}

	s->sv.gcc_va = gcc_va;
	s->sv.orig_vote = rd(gcc_va + VENICE_ADSP_GCC_VOTE_REG);
	s->sv.orig_cmd_rcgr = rd(gcc_va + VENICE_ADSP_GCC_S3_CMD_RCGR);
	s->sv.orig_cfg_rcgr = rd(gcc_va + VENICE_ADSP_GCC_S3_CFG_RCGR);
	s->sv.orig_m = rd(gcc_va + VENICE_ADSP_GCC_S3_M);
	s->sv.orig_n = rd(gcc_va + VENICE_ADSP_GCC_S3_N);
	s->sv.orig_d = rd(gcc_va + VENICE_ADSP_GCC_S3_D);

	if (s->sv.orig_vote == 0xffffffffu || s->sv.orig_cfg_rcgr == 0xffffffffu) {
		*skip_out = "gcc_dead";
		goto fail;
	}
	bool is_xo = (s->sv.orig_cfg_rcgr & 0x371eu) == 0u;
	if (!is_xo && !venice_adsp_wait_mask(gcc_va + VENICE_ADSP_GCC_S3_CMD_RCGR,
	    VENICE_ADSP_GCC_RCG_UPDATE, 0u, VENICE_ADSP_GCC_WAIT_US)) {
		*skip_out = "rcg_busy";
		goto fail;
	}
	if ((s->sv.orig_vote & VENICE_ADSP_GCC_SE3_VOTE_MASK) != VENICE_ADSP_GCC_SE3_VOTE_MASK) {
		wr(gcc_va + VENICE_ADSP_GCC_VOTE_REG, s->sv.orig_vote | VENICE_ADSP_GCC_SE3_VOTE_MASK);
		s->sv.vote_modified = true;
	}
	if (!is_xo) {
		wr(gcc_va + VENICE_ADSP_GCC_S3_CFG_RCGR, 0u);
		wr(gcc_va + VENICE_ADSP_GCC_S3_M, 0u);
		wr(gcc_va + VENICE_ADSP_GCC_S3_N, 0u);
		wr(gcc_va + VENICE_ADSP_GCC_S3_D, 0u);
		wr(gcc_va + VENICE_ADSP_GCC_S3_CMD_RCGR,
		    (s->sv.orig_cmd_rcgr & ~VENICE_ADSP_GCC_RCG_ROOT_OFF) | VENICE_ADSP_GCC_RCG_UPDATE);
		s->sv.rcg_modified = true;
		if (!venice_adsp_wait_mask(gcc_va + VENICE_ADSP_GCC_S3_CMD_RCGR,
		    VENICE_ADSP_GCC_RCG_UPDATE, 0u, VENICE_ADSP_GCC_WAIT_US)) {
			*skip_out = "rcg_tmo";
			goto fail;
		}
	}
	if (!venice_adsp_wait_mask(gcc_va + VENICE_ADSP_GCC_CBCR_2X, VENICE_ADSP_GCC_CLK_OFF, 0u, VENICE_ADSP_GCC_WAIT_US) ||
	    !venice_adsp_wait_mask(gcc_va + VENICE_ADSP_GCC_CBCR_CORE, VENICE_ADSP_GCC_CLK_OFF, 0u, VENICE_ADSP_GCC_WAIT_US) ||
	    !venice_adsp_wait_mask(gcc_va + VENICE_ADSP_GCC_CBCR_S3, VENICE_ADSP_GCC_CLK_OFF, 0u, VENICE_ADSP_GCC_WAIT_US)) {
		*skip_out = "clk_off";
		goto fail;
	}

	uint32_t qup_ver = qup_va != 0 ? rd(qup_va + VENICE_ADSP_QUP_HW_VER) : 0u;
	uint32_t fw_rev = rd(se_va + GENI_SE_FW_REVISION_RO);
	uint32_t if_dis = rd(se_va + GENI_SE_IF_DISABLE_RO);
	uint32_t se_st = rd(se_va + GENI_SE_STATUS);
	if (fw_rev == 0xffffffffu || fw_rev == 0u || if_dis == 0xffffffffu) {
		*skip_out = "se_dead";
		goto fail;
	}
	if (((fw_rev >> 8) & 0xffu) != GENI_SE_I2C) {
		*skip_out = "not_i2c";
		goto fail;
	}
	if ((se_st & VENICE_ADSP_SE_STATUS_BUSY) != 0u) {
		*skip_out = "se_busy";
		goto fail;
	}

	s->use_bb = ((if_dis & 1u) != 0u);
	if (!s->use_bb) {
		s->mode_str = "fifo";
		s->i2c.se.name = "i2c3";
		s->i2c.se.base = se_va;
		s->i2c.se.qup_version = qup_ver;
		s->i2c.source_hz = 19200000u;
		s->i2c.clock_select = 0u;
		wr(tlmm_va + VENICE_ADSP_GPIO44_OFF + VENICE_ADSP_TLMM_CTL_OFF,
		    venice_adsp_tlmm_cfg(s->sv.ctl44, VENICE_ADSP_TLMM_FUNC_QUP_I2C, false));
		wr(tlmm_va + VENICE_ADSP_GPIO45_OFF + VENICE_ADSP_TLMM_CTL_OFF,
		    venice_adsp_tlmm_cfg(s->sv.ctl45, VENICE_ADSP_TLMM_FUNC_QUP_I2C, false));
		if (hakios_geni_i2c_setup(&s->i2c, VENICE_CS35L43_I2C_HZ) != NULL) {
			hakios_geni_i2c_release(&s->i2c);
			s->i2c.se.base = 0;
			*skip_out = "se_setup";
			goto fail;
		}
	} else {
		s->mode_str = "bitbang";
		wr(tlmm_va + VENICE_ADSP_GPIO44_OFF + VENICE_ADSP_TLMM_CTL_OFF,
		    venice_adsp_tlmm_cfg(s->sv.ctl44, VENICE_ADSP_TLMM_FUNC_GPIO, false));
		wr(tlmm_va + VENICE_ADSP_GPIO45_OFF + VENICE_ADSP_TLMM_CTL_OFF,
		    venice_adsp_tlmm_cfg(s->sv.ctl45, VENICE_ADSP_TLMM_FUNC_GPIO, false));
		if (!venice_adsp_bb_sda_in(&s->sv) || !venice_adsp_bb_scl_high(&s->sv)) {
			*skip_out = "bus_low";
			goto fail;
		}
	}

	if (do_rst) {
		venice_adsp_rst_drive_high(&s->sv);
		sleep_ms(VENICE_ADSP_RST_SETTLE_MS);
		uint32_t post142 = rd(rst_t_va + VENICE_ADSP_TLMM_IO_OFF);
		uint32_t post159 = rd(rst_b_va + VENICE_ADSP_TLMM_IO_OFF);
		*rst_top_post_out = (post142 != 0xffffffffu && (post142 & VENICE_ADSP_TLMM_IO_IN) != 0u) ? 1u : 0u;
		*rst_bot_post_out = (post159 != 0xffffffffu && (post159 & VENICE_ADSP_TLMM_IO_IN) != 0u) ? 1u : 0u;
	}
	s->open = true;
	return true;

fail:
	venice_adsp_i2c3_restore(&s->sv);
	venice_adsp_unmap(s->se_map_va, s->se_map_sz);
	venice_adsp_unmap(s->qup_map_va, s->qup_map_sz);
	venice_adsp_unmap(s->gcc_map_va, s->gcc_map_sz);
	venice_adsp_unmap(s->rst_b_map_va, s->rst_b_map_sz);
	venice_adsp_unmap(s->rst_t_map_va, s->rst_t_map_sz);
	venice_adsp_unmap(s->tlmm_map_va, s->tlmm_map_sz);
	bzero(s, sizeof(*s));
	return false;
}

static bool v_audible_allowed;
static void
venice_adsp_set_audible_allowed(bool allowed)
{
	v_audible_allowed = allowed;
}
static struct {
	bool active;
	struct venice_adsp_i2c3_session i2c3;
	bool top_unmuted, bot_unmuted;
	bool ng_dirty[2];
	bool dsp_active[2];
	uint32_t saved_ng_cfg[2];
	uint32_t saved_cs_wake[2];
	uint32_t saved_be_cfg[2];
	bool pdn_probe;
	uint32_t pdn_before[2];
	vm_offset_t lpi_map_va;
	uint32_t lpi_map_sz;
	bool lpi_saved;
	uint32_t lpi_orig_ctl[4];
	uint32_t lpi_orig_io[4];
} v_audible;

static bool
venice_tail_protected(void)
{
	return v_audible.active && v_audible.dsp_active[0] && v_audible.dsp_active[1];
}

static bool
venice_adsp_audible_is_open(void)
{
	return v_audible.active && v_audible.i2c3.open;
}

static bool
venice_adsp_audible_side_unmuted(uint32_t side)
{
	return side == 0u ? v_audible.top_unmuted : v_audible.bot_unmuted;
}

/* Exact cs35l43_dlkm.ko cs35l43_pll_sysclk / cs35l43_fs_mon mapping (rodata+0xa75c/0xa95c) */
static void
venice_adsp_cs35l43_pll_for_hz(uint32_t clk_hz, uint32_t *pll_field_out, uint32_t *fs_mon_out)
{
	uint32_t pll_field = 0x00000420u; /* 3.072 MHz: 0x21 << 5 */
	uint32_t fs_mon = VENICE_CS35L43_FS_MON_3072K; /* 0x0003c024 */
	if (clk_hz == 1536000u) {
		pll_field = 0x00000360u; /* 0x1b << 5 */
		fs_mon = 0x00073047u;
	} else if (clk_hz == 6144000u) {
		pll_field = 0x00000500u; /* 0x28 << 5 */
		fs_mon = 0x00021012u; /* >6 MHz fallback in cs35l43_component_set_sysclk 0xf3bc */
	} else if (clk_hz == 12288000u) {
		pll_field = 0x00000660u; /* 0x33 << 5 */
		fs_mon = 0x00021012u;
	}
	if (pll_field_out != NULL) *pll_field_out = pll_field;
	if (fs_mon_out != NULL) *fs_mon_out = fs_mon;
}

static __attribute__((noinline, minsize)) void
venice_adsp_cs35l43_read_unmute_sts(struct venice_adsp_i2c3_session *s, uint8_t addr,
    uint32_t *st_global_out, uint32_t *st_blk_out, uint32_t *st_dac_out, uint32_t *st_gain_out)
{
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_GLOBAL_EN, st_global_out);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_BLK_EN, st_blk_out);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_DACPCM1_IN, st_dac_out);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_AMP_GAIN, st_gain_out);
}

static __attribute__((noinline, minsize)) bool
venice_adsp_cs35l43_pup_one(struct venice_adsp_i2c3_session *s, uint8_t addr,
    uint32_t cs_wake, uint32_t cs_be, uint32_t post_irq_out[4],
    uint32_t *st_global_out, uint32_t *st_blk_out, uint32_t *st_dac_out, uint32_t *st_gain_out)
{
	if (cs_wake != 0u) {
		/* Opt-in PWRMGT_CTL=0x2 per cs35l43_dsp_preload_ev (0xeba0) */
		(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_PWRMGT_CTL, 0x00000002u);
	}
	/* cs35l43_pup_patch + GLOBAL_EN=1 + AMP_EN=1 (per cs35l43_main_amp_event POST_PMU) */
	static const struct {
		uint32_t reg;
		uint32_t val;
	} pup_seq[] = {
		{ VENICE_CS35L43_REG_TESTKEY,   0x00000055u },
		{ VENICE_CS35L43_REG_TESTKEY,   0x000000aau },
		{ VENICE_CS35L43_REG_PATCH_PWR, 0x000f1aa0u },
		{ VENICE_CS35L43_REG_TESTKEY,   0x000000ccu },
		{ VENICE_CS35L43_REG_TESTKEY,   0x00000033u },
		{ VENICE_CS35L43_REG_GLOBAL_EN, 0x00000001u },
	};
	for (uint32_t i = 0u; i < sizeof(pup_seq) / sizeof(pup_seq[0]); i++) {
		if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, pup_seq[i].reg, pup_seq[i].val) != NULL) {
			return false;
		}
	}
	if (cs_be != 0xffffffffu) {
		if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_BLK_EN, cs_be) != NULL) {
			return false;
		}
	} else {
		if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_BLK_EN, 0x1u, 0x1u) != NULL) {
			return false;
		}
	}
	sleep_ms(2);
	/* Snapshot power-up/unmute IRQ1_STAT1..4, then W1C-clear so post_wr/pre_stop show only faults during playback. */
	if (post_irq_out != NULL) {
		post_irq_out[0] = 0xffffffffu;
		post_irq_out[1] = 0xffffffffu;
		post_irq_out[2] = 0xffffffffu;
		post_irq_out[3] = 0xffffffffu;
		(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_STAT, &post_irq_out[0]);
		(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_STAT2, &post_irq_out[1]);
		(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_STAT3, &post_irq_out[2]);
		(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_STAT4, &post_irq_out[3]);
	}
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_STAT, 0xffffffffu);
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_STAT2, 0xffffffffu);
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_STAT3, 0xffffffffu);
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_STAT4, 0xffffffffu);
	venice_adsp_cs35l43_read_unmute_sts(s, addr, st_global_out, st_blk_out, st_dac_out, st_gain_out);
	return true;
}

#include "venice_cs35l43_dsp.h"

static VENICE_CS35_COLD bool
venice_adsp_cs35l43_unmute_one(struct venice_adsp_i2c3_session *s, uint8_t addr, uint32_t dac_src,
    uint32_t cs_wake, uint32_t clk_hz, bool defer_pup, uint32_t *cs_be_out,
    uint32_t pre_irq_out[3], uint32_t post_irq_out[4],
    uint32_t *st_global_out, uint32_t *st_blk_out, uint32_t *st_dac_out, uint32_t *st_gain_out)
{
	uint32_t devid = 0u, pll_field = 0x00000420u, fs_mon = VENICE_CS35L43_FS_MON_3072K;
	uint32_t rx_slot = 0u, cs_fmt = 0x20200000u, cs_fw = 16u, cs_gain = VENICE_CS35L43_DEFAULT_GAIN;
	uint32_t cs_vol = 0xffffffffu, cs_be = 0xffffffffu, cs_ipk = VENICE_CS35L43_BST_IPK_4000MA;
	uint32_t cs_bst_ctl = VENICE_CS35L43_DEFAULT_BST_CTL, cs_bst_vctrl = 0xffffffffu;
	uint32_t cs_e7424 = 1u, cs_headroom_db = 6u; /* -6.0 dB default anti-clipping headroom (Halo limiter pmc=0 inactive) */
	uint32_t cs_vpbr = 1u, cs_vpbr_raw = 0xffffffffu, cs_ng_cfg = 0u;
	uint32_t vpbr_rb = 0xffffffffu, ng_rb = 0xffffffffu;
	const char *err = venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_DEVID, &devid);
	if (err != NULL || devid != VENICE_CS35L43_DEVID_VAL) {
		return false;
	}
	PE_parse_boot_argn("adsp_cs_rx_slot", &rx_slot, sizeof(rx_slot));
	rx_slot &= 7u;
	PE_parse_boot_argn("adsp_cs_fmt", &cs_fmt, sizeof(cs_fmt));
	PE_parse_boot_argn("adsp_cs_fw", &cs_fw, sizeof(cs_fw));
	if (v_graph.mi_wire) {
		/* Generic vendor XML uses S24_LE. Board-specific /odm/etc/audio/
		 * sku_pebble/resourcemanager_pebble_mtp.xml sets S32_LE.
		 * cs35l43_pcm_hw_params @ f1a0/f1e0 distinguishes these fields.
		 * Retain DSP_A (one bit delay). fs_mode is not ASP_FMT. */
		rx_slot = 0u;
		cs_fmt = 0x20200000u;
		cs_fw = v_graph.mi_wire == 4u ? 32u : 24u;
	}
	if (cs_fw != 16u && cs_fw != 24u && cs_fw != 32u) cs_fw = 16u;
	PE_parse_boot_argn("adsp_cs_gain", &cs_gain, sizeof(cs_gain));
	if (cs_gain > 20u) cs_gain = 20u;
	PE_parse_boot_argn("adsp_cs_vol", &cs_vol, sizeof(cs_vol));
	PE_parse_boot_argn("adsp_cs_headroom_db", &cs_headroom_db, sizeof(cs_headroom_db));
	if (cs_headroom_db > 24u) cs_headroom_db = 24u;
	/* DIG_PCM_VOL (0x6000) bits [13:3]: 11-bit signed two's complement, 0.125 dB/step (8 steps/dB);
	 * bit 15 (AMP_HPF_PCM_EN) is preserved by mask 0x3ff8u. -6 dB = -48 steps = 0x7d0 << 3 = 0x3e80. */
	uint32_t dig_vol_field = (((uint32_t)(-(int32_t)(cs_headroom_db * 8u))) & 0x7ffu) << 3;
	PE_parse_boot_argn("adsp_cs_be", &cs_be, sizeof(cs_be));
	PE_parse_boot_argn("adsp_cs_ipk", &cs_ipk, sizeof(cs_ipk));
	PE_parse_boot_argn("adsp_cs_bst_ctl", &cs_bst_ctl, sizeof(cs_bst_ctl));
	PE_parse_boot_argn("adsp_cs_bst_vctrl", &cs_bst_vctrl, sizeof(cs_bst_vctrl));
	PE_parse_boot_argn("adsp_cs_errata7424", &cs_e7424, sizeof(cs_e7424));
	PE_parse_boot_argn("adsp_vpbr", &cs_vpbr, sizeof(cs_vpbr));
	PE_parse_boot_argn("adsp_vpbr_raw", &cs_vpbr_raw, sizeof(cs_vpbr_raw));
	PE_parse_boot_argn("adsp_ng_cfg", &cs_ng_cfg, sizeof(cs_ng_cfg));
	if (cs_ng_cfg != 0u && cs_ng_cfg != VENICE_CS35L43_NG_CFG_SPEAKER) {
		tell("VENICE-ADSP-NG: blocked val=0x%x\n", cs_ng_cfg);
		return false;
	}
	const uint32_t expected_ng_cfg = (cs_ng_cfg != 0u) ? VENICE_CS35L43_NG_CFG_SPEAKER : VENICE_CS35L43_NG_CFG_IDLE;
	/* Verified in cs35l43_dlkm.ko .data+0x488/.data+0x4f8: ASPRX1 shift=0, ASPRX2 shift=8 */
	uint32_t asp_data5 = (rx_slot & 7u) | (((rx_slot + 1u) & 7u) << 8);
	const bool local_rx1 = v_graph.mi_wire >= 3u;
	if (v_graph.mi_wire == 4u &&
	    (cs_gain != VENICE_CS35L43_DEFAULT_GAIN || cs_vol != UINT32_MAX || cs_headroom_db != 6u ||
	    cs_ipk != VENICE_CS35L43_BST_IPK_4000MA || cs_bst_ctl != VENICE_CS35L43_DEFAULT_BST_CTL ||
	    cs_bst_vctrl != UINT32_MAX || cs_be != UINT32_MAX || !cs_e7424 || !cs_vpbr ||
	    cs_vpbr_raw != UINT32_MAX || !v_graph.limiter_en || clk_hz != VENICE_MI_BCLK_HZ ||
	    dac_src != 8u || s->use_bb)) {
		tell("VENICE-ADSP-WL32: blocked non-baseline controls addr=0x%x\n", (uint32_t)addr);
		return false;
	}
	uint32_t asp_mask = 0x00000707u, asp_enable = 0x00030000u, ramp = 2u;
	if (local_rx1) {
		/* Android idle mixer T/B ASPRX1=0/1, ASPRX2=2/4, ASPRX3=2.
		 * Only RX1 carries this amplifier's channel. Keep RX2 disabled
		 * since its parked slot is outside the two active time slots.
		 * cs35l43_dlkm.ko .rodata+0x6ce8 selects 4 ms at index 4. */
		asp_data5 = addr == VENICE_CS35L43_TOP_ADDR ? 0x00020200u : 0x00020401u;
		asp_mask = 0x00070707u;
		asp_enable = 0x00010000u;
		ramp = 4u;
	}
	venice_adsp_cs35l43_pll_for_hz(clk_hz, &pll_field, &fs_mon);
	if (pre_irq_out != NULL) {
		pre_irq_out[0] = 0xffffffffu;
		pre_irq_out[1] = 0xffffffffu;
		pre_irq_out[2] = 0xffffffffu;
		(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_STAT, &pre_irq_out[0]);
		(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_STAT2, &pre_irq_out[1]);
		(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_STAT3, &pre_irq_out[2]);
	}
	/* Errata + vendor cs35l43_component_set_sysclk(clk_hz) + FS_MON + TDM DSP_A + route & amp ON */
	const struct {
		uint32_t reg;
		uint32_t mask;
		uint32_t val;
	} init_seq[] = {
		{ VENICE_CS35L43_REG_ERRATA_7404,  0xffffffffu, 0x11330000u },
		{ VENICE_CS35L43_REG_ERRATA_3850,  0xffffffffu, 0x50000802u },
		/* Exact cs35l43_dlkm.ko cs35l43_component_set_sysclk sequence (0xf3dc..0xf4ac) */
		{ VENICE_CS35L43_REG_PLL_CLK_CTRL, 0x00000800u, 0x00000800u }, /* PLL bypass/hold */
		{ VENICE_CS35L43_REG_PLL_CLK_CTRL, 0x000007e0u, pll_field },   /* REFCLK_CONFIG (matched to clk_hz) */
		{ VENICE_CS35L43_REG_PLL_CLK_CTRL, 0x00000010u, 0x00000000u }, /* PLL_FORCE_EN=0 edge */
		{ VENICE_CS35L43_REG_PLL_CLK_CTRL, 0x00000007u, 0x00000000u }, /* REFCLK_SRC=BCLK (0) */
		{ VENICE_CS35L43_REG_PLL_CLK_CTRL, 0x00000800u, 0x00000000u }, /* clear bypass/hold */
		{ VENICE_CS35L43_REG_PLL_CLK_CTRL, 0x00000010u, 0x00000010u }, /* PLL_FORCE_EN=1 edge */
		{ VENICE_CS35L43_REG_FS_MON,       0xffffffffu, fs_mon },      /* matched to clk_hz */
		{ VENICE_CS35L43_REG_SAMPLE_RATE,  0x0000001fu, 0x00000003u }, /* 48000 Hz */
		{ VENICE_CS35L43_REG_PWR_CTRL3,    0x00001000u, 0x00001000u }, /* low-pwr-mode-standby */
		{ VENICE_CS35L43_REG_ASP_DATA1,    0x00000003u, 0x00000003u }, /* asp-sdout-hiz */
		{ VENICE_CS35L43_REG_SP_RATE_CTRL, 0x0000007fu, (pll_field >> 5) & 0x7fu }, /* SP_RATE_CTRL (matched to clk_hz) */
		{ VENICE_CS35L43_REG_ASP_CTRL2,    0xffff0744u, cs_fmt },      /* 32-bit TDM slots, DSP_A, slave (default 0x20200000) */
		{ VENICE_CS35L43_REG_ASP_FRAME1,   0x0000003fu, cs_fw },       /* TX width (default 16) */
		{ VENICE_CS35L43_REG_ASP_FRAME5,   0x0000003fu, cs_fw },       /* RX width (default 16) */
		{ VENICE_CS35L43_REG_ASP_DATA5,    asp_mask, asp_data5 },   /* receive slot positions */
		{ VENICE_CS35L43_REG_ASP_EN1,      0x00030000u, asp_enable }, /* enable the routed receivers only */
		{ VENICE_CS35L43_REG_DIG_PCM_VOL,  0x00003fffu, (dig_vol_field | ramp) }, /* -6 dB default, preserve HPF bit 15 */
		{ VENICE_CS35L43_REG_AMP_GAIN,     0x000003e0u, (cs_gain << 5) }, /* gain 10/20 (+10.5 dB) default headroom */
	};
	for (uint32_t i = 0u; i < sizeof(init_seq) / sizeof(init_seq[0]); i++) {
		if (init_seq[i].mask == 0xffffffffu) {
			err = venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, init_seq[i].reg, init_seq[i].val);
		} else {
			err = venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, s->use_bb, addr,
			    init_seq[i].reg, init_seq[i].mask, init_seq[i].val);
		}
		if (err != NULL) {
			return false;
		}
	}
	if (cs_vol != 0xffffffffu) {
		if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_DIG_PCM_VOL, cs_vol) != NULL) {
			return false;
		}
	}
	if (cs_ipk <= 0x7fu) {
		/* Exact cs35l43_component_probe 0x1624: 4000mA -> 0x40 in 0x3808[6:0] */
		if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_BST_IPK, 0x7fu, cs_ipk) != NULL) {
			return false;
		}
	}
	if (cs_bst_ctl <= 2u) {
		/* Enforce Class-H tracking (0x1) by default (0=ctrl-port, 1=Class-H, 2=MDSYNC); guards warm-reboot state. */
		if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_BST_CTL, 0x3u, cs_bst_ctl) != NULL) {
			return false;
		}
	}
	if (cs_bst_vctrl <= 0xffu) {
		/* Opt-in boost ceiling override (reset/OTP default 0xaa ~ 11.05 V left untouched when unset). */
		if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_BST_VCTRL, 0xffu, cs_bst_vctrl) != NULL) {
			return false;
		}
	}
	if (cs_vpbr != 0u && cs_vpbr_raw != 0xffffffffu) {
		/* Explicit verified raw override for VPBR_CFG (0x6404). When unset, hardware reset
		 * default (0x02aa1905) is preserved without guessing unpublished CS35L43 bit shifts. */
		if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_VPBR_CFG, cs_vpbr_raw) != NULL) {
			return false;
		}
	}
	if (cs_ng_cfg != 0u) {
		if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_NG_CFG, cs_ng_cfg) != NULL) {
			tell("VENICE-ADSP-NG: addr=0x%x set=0x%x rb=0xffffffff ok=0\n", (uint32_t)addr, cs_ng_cfg);
			return false;
		}
		if (addr == VENICE_CS35L43_TOP_ADDR) v_audible.ng_dirty[0] = true;
		else if (addr == VENICE_CS35L43_BOT_ADDR) v_audible.ng_dirty[1] = true;
	}
	{
		uint32_t side_idx = (addr == VENICE_CS35L43_TOP_ADDR) ? 0u : 1u;
		v_audible.saved_ng_cfg[side_idx] = expected_ng_cfg;
		v_audible.saved_cs_wake[side_idx] = cs_wake;
		v_audible.saved_be_cfg[side_idx] = cs_be;
	}
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_VPBR_CFG, &vpbr_rb);
	const char *ng_err = venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_NG_CFG, &ng_rb);
	if (cs_ng_cfg != 0u) {
		bool ng_ok = (ng_err == NULL && ng_rb == expected_ng_cfg);
		tell("VENICE-ADSP-NG: addr=0x%x set=0x%x rb=0x%x ok=%u\n",
		    (uint32_t)addr, cs_ng_cfg, ng_err == NULL ? ng_rb : 0xffffffffu, ng_ok ? 1u : 0u);
		if (!ng_ok) return false;
	}
	tell("VENICE-ADSP-CODEC-VPBR: addr=0x%x en=%u mode=%s vpbr_cfg=0x%x ng_cfg=0x%x dts=[%u,%u,%u,%u,%u,%u,%u]\n",
	    addr, cs_vpbr != 0u ? 1u : 0u,
	    (cs_vpbr != 0u && cs_vpbr_raw != 0xffffffffu) ? "raw_ovr" : "ro_safe",
	    vpbr_rb, ng_rb,
	    VENICE_CS35L43_DTS_VPBR_ENABLE, VENICE_CS35L43_DTS_VPBR_REL_RATE,
	    VENICE_CS35L43_DTS_VPBR_WAIT, VENICE_CS35L43_DTS_VPBR_ATK_RATE,
	    VENICE_CS35L43_DTS_VPBR_ATK_VOL, VENICE_CS35L43_DTS_VPBR_MAX_ATT,
	    VENICE_CS35L43_DTS_VPBR_THLD);
	if (cs_e7424 != 0u) {
		/* Exact cs35l43_probe 0xd67c..0xd6b4 */
		(void)venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_ERRATA_7424, 0x01u, 0x01u);
		(void)venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_ERRATA_7424, 0x7eu, 0x02u);
	}
	if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_DACPCM1_IN, 0x3fu, dac_src) != NULL) {
		return false;
	}
	if (local_rx1) {
		/* Do not assert GLOBAL_EN with a failed or stale route. Avoid
		 * the idle Android PCM Source=Zero and the unloaded DSP path. */
		uint32_t slots = 0u, en = 0u, dac = 0u, vol = 0u;
		bool route_ok =
		    !venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_ASP_DATA5, &slots) &&
		    !venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_ASP_EN1, &en) &&
		    !venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_DACPCM1_IN, &dac) &&
		    !venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_DIG_PCM_VOL, &vol) &&
		    (slots & asp_mask) == asp_data5 && (en & 0x30000u) == asp_enable &&
		    (dac & 0x3fu) == 8u && (vol & 0x3fffu) == (dig_vol_field | ramp);
		if (v_graph.mi_wire == 4u) {
			/* No new gain or boost settings. Reject any change from the
			 * measured R1204 controls before GLOBAL_EN, including the HPF.
			 * Allow ng_rb == expected_ng_cfg for opt-in adsp_ng_cfg=16245. */
			uint32_t tx = 0, rx = 0, fmt = 0, gn = 0, pc3 = 0, ipk = 0, bst_ctl = 0;
#define V57_OBSERVE(reg, out) (!venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr, \
			    (reg), &(out)) && (out) != UINT32_MAX)
			route_ok = route_ok && (vol & 0xbfffu) == 0xbe84u && vpbr_rb == 0x02aa1905u &&
			    ng_rb == expected_ng_cfg && V57_OBSERVE(VENICE_CS35L43_REG_ASP_FRAME1, tx) &&
			    V57_OBSERVE(VENICE_CS35L43_REG_ASP_FRAME5, rx) &&
			    V57_OBSERVE(VENICE_CS35L43_REG_ASP_CTRL2, fmt) &&
			    V57_OBSERVE(VENICE_CS35L43_REG_AMP_GAIN, gn) &&
			    V57_OBSERVE(VENICE_CS35L43_REG_PWR_CTRL3, pc3) &&
			    V57_OBSERVE(VENICE_CS35L43_REG_BST_IPK, ipk) &&
			    V57_OBSERVE(VENICE_CS35L43_REG_BST_CTL, bst_ctl) &&
			    (rx & 63u) == 32u && (tx & 63u) == 32u && fmt == 0x20200000u &&
			    (gn & 0x3e0u) == 0x140u && (pc3 & 0x1000u) &&
			    (ipk & 0x7fu) == 0x40u && (bst_ctl & 3u) == 1u;
#undef V57_OBSERVE
			tell("VENICE-ADSP-WL32: addr=0x%x tx=%u rx=%u fmt=0x%x vol=0x%x gain=0x%x ok=%u\n",
			    (uint32_t)addr, tx & 63u, rx & 63u, fmt, vol, gn, route_ok ? 1u : 0u);
		}
		tell("VENICE-ADSP-RX1: addr=0x%x slot=0x%x en=0x%x dac=0x%x ramp=%u ok=%u\n",
		    addr, slots, en, dac, vol & 7u, route_ok ? 1u : 0u);
		if (!route_ok) return false;
	}
	/* W1C-clear sticky IRQ1_EINT_1..4 and apply cs35l43_probe IRQ1_MASK1..3 (0xd5ec..0xd674) before GLOBAL_EN=1.
	 *   IRQ1_MASK1 (0x10110): clear 0x18704100 (DC_DET/AMP_SHORT/LBST/VBST_UVP/VBST_OVP/WAKEUP); keep b15 masked.
	 *   IRQ1_MASK2 (0x10114): clear 0x00000009 (PLL_UNLOCK/PLL_LOCK); keep b1,2,4,5,21,22 masked.
	 *   IRQ1_MASK3 (0x10118): clear 0x000000c1 (STREAM_ARB/MPU/NMI). */
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_STAT, 0xffffffffu);
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_STAT2, 0xffffffffu);
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_STAT3, 0xffffffffu);
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_STAT4, 0xffffffffu);
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_MASK1, 0xffffffffu);
	(void)venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_MASK1, 0x18704100u, 0x0u);
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_MASK2, 0xffffffffu);
	(void)venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_MASK2, 0x00000009u, 0x0u);
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_MASK3, 0xffffffffu);
	(void)venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_MASK3, 0x000000c1u, 0x0u);
	if (cs_be_out != NULL) *cs_be_out = cs_be;
	if (defer_pup) {
		return true;
	}
	return venice_adsp_cs35l43_pup_one(s, addr, cs_wake, cs_be, post_irq_out,
	    st_global_out, st_blk_out, st_dac_out, st_gain_out);
}

static void
venice_adsp_cs35l43_restore_ng(struct venice_adsp_i2c3_session *s, uint8_t addr, uint32_t side)
{
	uint32_t ng_rb = 0xffffffffu;
	v_audible.ng_dirty[side] = false;
	const char *we = venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr,
	    VENICE_CS35L43_REG_NG_CFG, VENICE_CS35L43_NG_CFG_IDLE);
	const char *re = (we == NULL) ? venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr,
	    VENICE_CS35L43_REG_NG_CFG, &ng_rb) : we;
	bool ok = (we == NULL && re == NULL && ng_rb == VENICE_CS35L43_NG_CFG_IDLE);
	tell("VENICE-ADSP-NG: addr=0x%x restore=0x33 rb=0x%x ok=%u\n",
	    (uint32_t)addr, (we == NULL && re == NULL) ? ng_rb : 0xffffffffu, ok ? 1u : 0u);
}

static VENICE_CS35_COLD void
venice_adsp_cs35l43_mute_one(struct venice_adsp_i2c3_session *s, uint8_t addr)
{
	uint32_t side = (addr == VENICE_CS35L43_TOP_ADDR) ? 0u : 1u;
	if (v_audible.dsp_active[side]) {
		uint32_t dac_rb = 0xffffffffu, core_rb = 0xffffffffu;
		(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr,
		    VENICE_CS35L43_REG_MBOX_CMD, VENICE_CS35L43_MBOX_PAUSE);
		sleep_ms(2);
		bool dac_ok = venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, s->use_bb, addr,
		    VENICE_CS35L43_REG_DACPCM1_IN, 0x3fu, VENICE_CS35L43_DAC_SRC_ASPRX1) == NULL &&
		    venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr,
		    VENICE_CS35L43_REG_DACPCM1_IN, &dac_rb) == NULL &&
		    (dac_rb & 0x3fu) == VENICE_CS35L43_DAC_SRC_ASPRX1;
		(void)venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_BLK_EN, 0x1u, 0x0u);
		if (v_audible.ng_dirty[side]) {
			venice_adsp_cs35l43_restore_ng(s, addr, side);
		}
		bool halt_ok = venice_cs35_halo_halt_one(s, addr, false, &core_rb);
		(void)venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, s->use_bb, addr,
		    VENICE_CS35L43_REG_IRQ1_MASK1, VENICE_CS35L43_IRQ1_MBOX_MASK, VENICE_CS35L43_IRQ1_MBOX_MASK);
		(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr,
		    VENICE_CS35L43_REG_PWRMGT_CTL, 0x0u);
		v_audible.dsp_active[side] = false;
		tell("VENICE-ADSP-DSP: stop addr=0x%x dac=0x%x core=0x%x ok=%u\n",
		    (uint32_t)addr, dac_rb, core_rb, (dac_ok && halt_ok && !(core_rb & 1u)) ? 1u : 0u);
	} else {
		(void)venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_BLK_EN, 0x1u, 0x0u);
		if (v_audible.ng_dirty[side]) {
			venice_adsp_cs35l43_restore_ng(s, addr, side);
		}
	}
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_TESTKEY, 0x55u);
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_TESTKEY, 0xaau);
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_PATCH_PWR, 0x000f1aa3u);
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_TESTKEY, 0xccu);
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_TESTKEY, 0x33u);
	sleep_ms(1);
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_GLOBAL_EN, 0u);
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_ASP_EN1, 0u);
}

/*
 * Safe low-power standby for one CS35L43 (used by PM screen-off when idle and
 * bottom amp shutdown when switched to top-earpiece 0x40 route). Strictly
 * preserves HALO_CORE_CTL bit 7 (0x80), MPU, and loaded Halo firmware in SRAM.
 */
static VENICE_CS35_COLD bool
venice_adsp_audible_standby_one(uint32_t side)
{
	struct venice_adsp_i2c3_session *s = &v_audible.i2c3;
	uint8_t addr = side == 0u ? VENICE_CS35L43_TOP_ADDR : VENICE_CS35L43_BOT_ADDR;
	bool ok = true;
	if (!v_audible.active || !s->open || s->use_bb) {
		return false;
	}
	if (v_audible.dsp_active[side]) {
		uint32_t dac_rb = 0xffffffffu, core_rb = 0xffffffffu;
		if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_MBOX_CMD, VENICE_CS35L43_MBOX_PAUSE) != NULL) ok = false;
		sleep_ms(2);
		if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_DACPCM1_IN, 0x3fu, VENICE_CS35L43_DAC_SRC_ASPRX1) != NULL ||
		    venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_DACPCM1_IN, &dac_rb) != NULL ||
		    (dac_rb & 0x3fu) != VENICE_CS35L43_DAC_SRC_ASPRX1) ok = false;
		if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_BLK_EN, 0x1u, 0x0u) != NULL) ok = false;
		if (v_audible.ng_dirty[side]) {
			venice_adsp_cs35l43_restore_ng(s, addr, side);
		}
		if (!venice_cs35_halo_pause_preserve_b7(s, addr, &core_rb) ||
		    (core_rb & 0x81u) != 0x80u) ok = false;
		if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_IRQ1_MASK1, VENICE_CS35L43_IRQ1_MBOX_MASK,
		    VENICE_CS35L43_IRQ1_MBOX_MASK) != NULL) ok = false;
		if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_PWRMGT_CTL, 0x0u) != NULL) ok = false;
	} else {
		if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_BLK_EN, 0x1u, 0x0u) != NULL) ok = false;
		if (v_audible.ng_dirty[side]) {
			venice_adsp_cs35l43_restore_ng(s, addr, side);
		}
	}
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr, VENICE_CS35L43_REG_TESTKEY, 0x55u);
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr, VENICE_CS35L43_REG_TESTKEY, 0xaau);
	if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr,
	    VENICE_CS35L43_REG_PATCH_PWR, 0x000f1aa3u) != NULL) ok = false;
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr, VENICE_CS35L43_REG_TESTKEY, 0xccu);
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr, VENICE_CS35L43_REG_TESTKEY, 0x33u);
	sleep_ms(1);
	if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr,
	    VENICE_CS35L43_REG_GLOBAL_EN, 0u) != NULL) ok = false;
	if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr,
	    VENICE_CS35L43_REG_ASP_EN1, 0u) != NULL) ok = false;
	if (side == 0u) v_audible.top_unmuted = false;
	else v_audible.bot_unmuted = false;
	return ok;
}

/*
 * Wake one CS35L43 cleanly from low-power standby, verifying DEVID,
 * HALO_CORE_CTL bit 7 (0x80), NG_CFG, GLOBAL_EN, BLK_EN, and DAC route.
 */
static VENICE_CS35_COLD bool
venice_adsp_audible_resume_one(uint32_t side)
{
	struct venice_adsp_i2c3_session *s = &v_audible.i2c3;
	uint8_t addr = side == 0u ? VENICE_CS35L43_TOP_ADDR : VENICE_CS35L43_BOT_ADDR;
	uint32_t devid = 0u, core_rb = 0xffffffffu, ge = 0u, be = 0u, dac = 0u;
	if (!v_audible.active || !s->open || s->use_bb) {
		return false;
	}
	if (venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
	    VENICE_CS35L43_REG_DEVID, &devid) != NULL || devid != VENICE_CS35L43_DEVID_VAL) {
		return false;
	}
	if (v_audible.dsp_active[side]) {
		if (venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_HALO_CORE_CTL, &core_rb) != NULL ||
		    (core_rb & 0x80u) == 0u) {
			return false;
		}
	}
	if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr,
	    VENICE_CS35L43_REG_ASP_EN1, 0x00010000u) != NULL) {
		return false;
	}
	if (v_audible.saved_cs_wake[side] != 0u) {
		(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_PWRMGT_CTL, 0x00000002u);
	}
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr, VENICE_CS35L43_REG_TESTKEY, 0x55u);
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr, VENICE_CS35L43_REG_TESTKEY, 0xaau);
	if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr,
	    VENICE_CS35L43_REG_PATCH_PWR, 0x000f1aa0u) != NULL) {
		return false;
	}
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr, VENICE_CS35L43_REG_TESTKEY, 0xccu);
	(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr, VENICE_CS35L43_REG_TESTKEY, 0x33u);
	if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr,
	    VENICE_CS35L43_REG_GLOBAL_EN, 0x00000001u) != NULL) {
		return false;
	}
	uint32_t want_ng = v_audible.saved_ng_cfg[side];
	if (want_ng == VENICE_CS35L43_NG_CFG_SPEAKER) {
		if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_NG_CFG, want_ng) != NULL) {
			return false;
		}
		v_audible.ng_dirty[side] = true;
	}
	uint32_t want_dac = v_audible.dsp_active[side] ? VENICE_CS35L43_DAC_SRC_DSP : VENICE_CS35L43_DAC_SRC_ASPRX1;
	uint32_t want_be = (v_audible.saved_be_cfg[side] != 0xffffffffu) ? v_audible.saved_be_cfg[side] : 0x3321u;
	if (v_audible.dsp_active[side]) {
		(void)venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_IRQ1_MASK1, VENICE_CS35L43_IRQ1_MBOX_MASK, 0x0u);
		if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_HALO_CORE_CTL, 0x1u, 0x1u) != NULL) {
			return false;
		}
		if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_HALO_WDT_CTL, 0x1u, 0x1u) != NULL) {
			return false;
		}
		(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_MBOX_CMD, VENICE_CS35L43_MBOX_PLAY);
		sleep_ms(2);
	}
	if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addr,
	    VENICE_CS35L43_REG_DACPCM1_IN, 0x3fu, want_dac) != NULL) {
		return false;
	}
	if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr,
	    VENICE_CS35L43_REG_BLK_EN, want_be) != NULL) {
		return false;
	}
	sleep_ms(1);
	bool ok =
	    venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr, VENICE_CS35L43_REG_GLOBAL_EN, &ge) == NULL &&
	    venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr, VENICE_CS35L43_REG_BLK_EN, &be) == NULL &&
	    venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr, VENICE_CS35L43_REG_DACPCM1_IN, &dac) == NULL &&
	    (ge & 1u) == 1u && (be & 1u) == 1u && (dac & 0x3fu) == want_dac;
	if (ok && v_audible.dsp_active[side]) {
		ok = venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_HALO_CORE_CTL, &core_rb) == NULL &&
		    (core_rb & 0x81u) == 0x81u;
	}
	if (ok) {
		if (side == 0u) v_audible.top_unmuted = true;
		else v_audible.bot_unmuted = true;
	}
	return ok;
}

static void
venice_adsp_lpi_mux_apply(uint32_t lpi_mux_mode)
{
	static const uint32_t lpi_pins[4] = { 10u, 11u, 15u, 16u };
	uint32_t lpi_io_hi = 1u;

	if (!v_audible_allowed || lpi_mux_mode == 0u || v_audible.lpi_saved) {
		return;
	}
	PE_parse_boot_argn("adsp_lpi_io_hi", &lpi_io_hi, sizeof(lpi_io_hi));
	if (!v_audible.active) {
		bzero(&v_audible, sizeof(v_audible));
		v_audible.active = true;
	}
	vm_offset_t lpi_va = venice_adsp_map_unmappable(VENICE_ADSP_LPI_TLMM_PHYS,
	    VENICE_ADSP_LPI_TLMM_SIZE, VM_WIMG_IO, &v_audible.lpi_map_va, &v_audible.lpi_map_sz);
	if (lpi_va != 0) {
		uint32_t after_ctl[4] = { 0u, 0u, 0u, 0u };
		uint32_t after_io[4] = { 0u, 0u, 0u, 0u };
		bool any_dead = false;
		for (uint32_t i = 0u; i < 4u; i++) {
			vm_offset_t pva = lpi_va + lpi_pins[i] * VENICE_ADSP_LPI_GPIO_STRIDE;
			v_audible.lpi_orig_ctl[i] = rd(pva + VENICE_ADSP_LPI_CFG_OFF);
			v_audible.lpi_orig_io[i] = rd(pva + VENICE_ADSP_LPI_IO_OFF);
			if (v_audible.lpi_orig_ctl[i] == 0xffffffffu) {
				any_dead = true;
				break;
			}
		}
		if (!any_dead) {
			v_audible.lpi_saved = true;
			for (uint32_t i = 0u; i < 4u; i++) {
				vm_offset_t pva = lpi_va + lpi_pins[i] * VENICE_ADSP_LPI_GPIO_STRIDE;
				uint32_t next_ctl = (v_audible.lpi_orig_ctl[i] & ~0x3ffu) |
				    VENICE_ADSP_LPI_CFG_I2S1_ACTIVE;
				if (lpi_io_hi != 0u) {
					/* Match DTS lpi_i2s1_*_active output-high (pinctrl_lpi_dlkm lpi_config_set) */
					uint32_t next_io = (v_audible.lpi_orig_io[i] & ~0x3u) |
					    VENICE_ADSP_LPI_IO_OUT_HIGH;
					wr(pva + VENICE_ADSP_LPI_IO_OFF, next_io);
				}
				wr(pva + VENICE_ADSP_LPI_CFG_OFF, next_ctl);
				after_ctl[i] = rd(pva + VENICE_ADSP_LPI_CFG_OFF);
				after_io[i] = rd(pva + VENICE_ADSP_LPI_IO_OFF);
			}
			tell("VENICE-ADSP-LPIMUX: pins=[10,11,15,16] before=[0x%x,0x%x,0x%x,0x%x] after=[0x%x,0x%x,0x%x,0x%x] io=[0x%x,0x%x,0x%x,0x%x]\n",
			    v_audible.lpi_orig_ctl[0], v_audible.lpi_orig_ctl[1],
			    v_audible.lpi_orig_ctl[2], v_audible.lpi_orig_ctl[3],
			    after_ctl[0], after_ctl[1], after_ctl[2], after_ctl[3],
			    after_io[0], after_io[1], after_io[2], after_io[3]);
		} else {
			tell("VENICE-ADSP-LPIMUX: skip=dead\n");
			venice_adsp_unmap(v_audible.lpi_map_va, v_audible.lpi_map_sz);
			v_audible.lpi_map_va = 0;
			v_audible.lpi_map_sz = 0;
		}
	} else {
		tell("VENICE-ADSP-LPIMUX: skip=map_fail\n");
	}
}

static VENICE_CS35_COLD bool
venice_adsp_audible_prepare(uint32_t lpi_mux_mode, uint32_t stereo_mode)
{
	uint32_t rst_t0 = 0u, rst_b0 = 0u, rst_t1 = 0u, rst_b1 = 0u;
	uint32_t cs_wake = 0u, bot_slot = (stereo_mode != 0u) ? 1u : 0u;
	uint32_t cs_dac_ovr = 0xffffffffu;
	uint32_t clk_hz = __atomic_load_n(&venice_gpr_st.prm_clk_hz_held, __ATOMIC_ACQUIRE);
	uint32_t pre_t[3] = { 0u, 0u, 0u }, pre_b[3] = { 0u, 0u, 0u };
	uint32_t post_t[4] = { 0u, 0u, 0u, 0u }, post_b[4] = { 0u, 0u, 0u, 0u };
	const char *skip_reason = NULL;

	if (!v_audible_allowed) {
		tell("VENICE-ADSP-CODEC-UNMUTE: blocked(unmute=0,tone=0)\n");
		return false;
	}
	if (clk_hz == 0u) {
		clk_hz = VENICE_PRM_CLK_HZ_48K_TDM;
	}
	PE_parse_boot_argn("adsp_cs_wake", &cs_wake, sizeof(cs_wake));
	PE_parse_boot_argn("adsp_bot_slot", &bot_slot, sizeof(bot_slot));
	PE_parse_boot_argn("adsp_cs_dac", &cs_dac_ovr, sizeof(cs_dac_ovr));
	if (v_graph.mi_wire) {
		bot_slot = v_graph.mi_wire == 2u ? 0u : 1u;
		cs_dac_ovr = 0xffffffffu;
	}
	bot_slot = (bot_slot != 0u) ? 1u : 0u;
	uint32_t top_dac = (cs_dac_ovr != 0xffffffffu) ? (cs_dac_ovr & 0x3fu) : 0x08u;
	uint32_t bot_dac = (cs_dac_ovr != 0xffffffffu) ? (cs_dac_ovr & 0x3fu) :
	    (bot_slot != 0u ? 0x09u /* ASPRX2 (slot 1) */ : 0x08u /* ASPRX1 (slot 0 mono) */);

	if (v_graph.mi_wire >= 3u) bot_dac = 0x08u; /* bottom ASPRX1 now selects slot 1 */
	if (!v_audible.active) {
		bzero(&v_audible, sizeof(v_audible));
		v_audible.active = true;
	}
	/* Idempotent: already applied before GRAPH_PREPARE/START in venice_adsp_graph_run(). */
	venice_adsp_lpi_mux_apply(lpi_mux_mode);

	if (!venice_adsp_i2c3_open(&v_audible.i2c3, true, &rst_t0, &rst_b0, &rst_t1, &rst_b1, &skip_reason)) {
		tell("VENICE-ADSP-CODEC-UNMUTE: ok=0 skip=%s rst=(g142:%u->%u,g159:%u->%u)\n",
		    skip_reason != NULL ? skip_reason : "unknown", rst_t0, rst_t1, rst_b0, rst_b1);
		venice_adsp_audible_cleanup(false);
		return false;
	}

	uint32_t t_g = 0u, t_b = 0u, t_d = 0u, t_gn = 0u, t_be_cfg = 0xffffffffu;
	uint32_t b_g = 0u, b_b = 0u, b_d = 0u, b_gn = 0u, b_be_cfg = 0xffffffffu;
	uint32_t dsp_fw = 0u;
	PE_parse_boot_argn("adsp_dsp_fw", &dsp_fw, sizeof(dsp_fw));
	bool want_dsp = false;
	if (dsp_fw == 1u) {
		want_dsp = true;
	} else if (dsp_fw != 0u) {
		tell("VENICE-ADSP-DSP: ok=0 err=bad_arg side=2 st=0x0/0x0 ast=0x0/0x0 fallback=asprx1\n");
	}
	v_audible.top_unmuted = venice_adsp_cs35l43_unmute_one(&v_audible.i2c3, VENICE_CS35L43_TOP_ADDR,
	    top_dac, cs_wake, clk_hz, want_dsp, &t_be_cfg, pre_t, post_t, &t_g, &t_b, &t_d, &t_gn);
	v_audible.bot_unmuted = (v_graph.mi_wire < 3u || v_audible.top_unmuted) &&
	    venice_adsp_cs35l43_unmute_one(&v_audible.i2c3, VENICE_CS35L43_BOT_ADDR,
	    bot_dac, cs_wake, clk_hz, want_dsp, &b_be_cfg, pre_b, post_b, &b_g, &b_b, &b_d, &b_gn);
	if (want_dsp) {
		bool pup_called[2] = { false, false };
		bool pup_ok[2] = { false, false };
		if (v_audible.top_unmuted || v_audible.bot_unmuted) {
			(void)venice_cs35_dsp_bringup(&v_audible.i2c3, v_audible.top_unmuted, v_audible.bot_unmuted,
			    cs_wake, t_be_cfg, b_be_cfg, post_t, post_b,
			    &t_g, &t_b, &t_d, &t_gn, &b_g, &b_b, &b_d, &b_gn,
			    pup_called, pup_ok, v_audible.dsp_active);
		}
		if (v_audible.top_unmuted) {
			if (!pup_called[0]) {
				v_audible.top_unmuted = venice_adsp_cs35l43_pup_one(&v_audible.i2c3, VENICE_CS35L43_TOP_ADDR, cs_wake, t_be_cfg,
				    post_t, &t_g, &t_b, &t_d, &t_gn);
			} else {
				v_audible.top_unmuted = pup_ok[0];
				if (!v_audible.dsp_active[0]) {
					venice_adsp_cs35l43_read_unmute_sts(&v_audible.i2c3, VENICE_CS35L43_TOP_ADDR,
					    &t_g, &t_b, &t_d, &t_gn);
				}
			}
		}
		if (v_audible.bot_unmuted) {
			if (!pup_called[1]) {
				if (v_graph.mi_wire < 3u || v_audible.top_unmuted) {
					v_audible.bot_unmuted = venice_adsp_cs35l43_pup_one(&v_audible.i2c3, VENICE_CS35L43_BOT_ADDR, cs_wake, b_be_cfg,
					    post_b, &b_g, &b_b, &b_d, &b_gn);
				} else {
					v_audible.bot_unmuted = false;
				}
			} else {
				v_audible.bot_unmuted = pup_ok[1];
				if (!v_audible.dsp_active[1]) {
					venice_adsp_cs35l43_read_unmute_sts(&v_audible.i2c3, VENICE_CS35L43_BOT_ADDR,
					    &b_g, &b_b, &b_d, &b_gn);
				}
			}
		}
	}
	tell("VENICE-ADSP-CODEC-PREIRQ: top=[0x%x,0x%x,0x%x] bot=[0x%x,0x%x,0x%x] wake=%u bot_slot=%u hz=%u\n",
	    pre_t[0], pre_t[1], pre_t[2], pre_b[0], pre_b[1], pre_b[2], cs_wake ? 1u : 0u, bot_slot, clk_hz);
	tell("VENICE-ADSP-CODEC-POSTIRQ: top=[0x%x,0x%x,0x%x,0x%x] bot=[0x%x,0x%x,0x%x,0x%x]\n",
	    post_t[0], post_t[1], post_t[2], post_t[3], post_b[0], post_b[1], post_b[2], post_b[3]);
	tell("VENICE-ADSP-CODEC-UNMUTE: top=(ok=%u,ge=0x%x,be=0x%x,dac=0x%x,gn=0x%x) "
	    "bot=(ok=%u,ge=0x%x,be=0x%x,dac=0x%x,gn=0x%x) rst=(g142:%u->%u,g159:%u->%u)\n",
	    v_audible.top_unmuted ? 1u : 0u, t_g, t_b, t_d, t_gn,
	    v_audible.bot_unmuted ? 1u : 0u, b_g, b_b, b_d, b_gn,
	    rst_t0, rst_t1, rst_b0, rst_b1);
	if ((!v_audible.top_unmuted && !v_audible.bot_unmuted) ||
	    (v_graph.mi_wire >= 3u && (!v_audible.top_unmuted || !v_audible.bot_unmuted))) {
		venice_adsp_audible_cleanup(false);
		return false;
	}
	return true;
}

static void
venice_adsp_lpi_sample_io(const char *tag)
{
	static const uint32_t lpi_pins[4] = { 10u, 11u, 15u, 16u };
	uint32_t cfg[4] = { 0u, 0u, 0u, 0u };
	uint32_t io0[4] = { 0u, 0u, 0u, 0u };
	uint32_t io_or[4] = { 0u, 0u, 0u, 0u };
	uint32_t edges[4] = { 0u, 0u, 0u, 0u };
	uint32_t b1e[4] = { 0u, 0u, 0u, 0u };
	uint32_t hi[4] = { 0u, 0u, 0u, 0u };

	if (v_audible.lpi_map_va == 0) {
		return;
	}
	for (uint32_t i = 0u; i < 4u; i++) {
		vm_offset_t pva = v_audible.lpi_map_va + lpi_pins[i] * VENICE_ADSP_LPI_GPIO_STRIDE;
		cfg[i] = rd(pva + VENICE_ADSP_LPI_CFG_OFF);
		io0[i] = rd(pva + VENICE_ADSP_LPI_IO_OFF);
		io_or[i] = io0[i];
		uint32_t prev = io0[i] & 1u;
		uint32_t prev1 = (io0[i] >> 1) & 1u;
		if (prev != 0u) hi[i]++;
		for (uint32_t s = 0u; s < 256u; s++) {
			uint32_t w = rd(pva + VENICE_ADSP_LPI_IO_OFF);
			uint32_t cur = w & 1u;
			uint32_t cur1 = (w >> 1) & 1u;
			io_or[i] |= w;
			if (cur != prev) { edges[i]++; prev = cur; }
			if (cur1 != prev1) { b1e[i]++; prev1 = cur1; }
			if (cur != 0u) hi[i]++;
		}
		for (uint32_t s = 0u; s < 64u; s++) {
			spin_us(1u);
			uint32_t w = rd(pva + VENICE_ADSP_LPI_IO_OFF);
			uint32_t cur = w & 1u;
			uint32_t cur1 = (w >> 1) & 1u;
			io_or[i] |= w;
			if (cur != prev) { edges[i]++; prev = cur; }
			if (cur1 != prev1) { b1e[i]++; prev1 = cur1; }
			if (cur != 0u) hi[i]++;
		}
	}
	tell("VENICE-ADSP-LPIIO: tag=%s cfg=[0x%x,0x%x,0x%x,0x%x] io=[0x%x,0x%x,0x%x,0x%x] or=[0x%x,0x%x,0x%x,0x%x] edges=[%u,%u,%u,%u] b1e=[%u,%u,%u,%u] hi=[%u,%u,%u,%u]\n",
	    tag, cfg[0], cfg[1], cfg[2], cfg[3], io0[0], io0[1], io0[2], io0[3],
	    io_or[0], io_or[1], io_or[2], io_or[3],
	    edges[0], edges[1], edges[2], edges[3],
	    b1e[0], b1e[1], b1e[2], b1e[3], hi[0], hi[1], hi[2], hi[3]);
}

/* cs35l43_ultrasonic_mode_put, .text+0x2770 and +0x2790.
 * The native driver changes these two bits together. Read them directly,
 * never infer their state from High Rate PCM Source alone. */
#define VENICE_CS35L43_MODE_A 0x7400u
#define VENICE_CS35L43_MODE_B 0x4008u
#define VENICE_CS35L43_DIAG_START_BUDGET_US 3500u
struct venice_quiet_guard {
	uint64_t start, head;
	uint32_t kick;
};

static bool
venice_adsp_read_mode_reg(struct venice_adsp_i2c3_session *s, uint8_t addr, uint32_t reg,
    uint32_t *value, const struct venice_quiet_guard *guard)
{
	*value = UINT32_MAX;
	if (!s->open || s->use_bb) return false;
	/* A new kick, in-band audio, shutdown, or an exhausted time budget
	 * cancels remaining drain reads. Never retry a failed observation. */
	if (guard && (__atomic_load_n(&v_graph.feeder_stop, __ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&v_graph.sink_head, __ATOMIC_ACQUIRE) != guard->head ||
	    __atomic_load_n(&v_graph.zc_kick_seq, __ATOMIC_SEQ_CST) != guard->kick ||
	    now_us() - guard->start >= VENICE_CS35L43_DIAG_START_BUDGET_US)) return false;
	return !venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr, reg, value) &&
	    *value != UINT32_MAX;
}

static void
venice_adsp_read_mode(struct venice_adsp_i2c3_session *s, uint8_t addr,
    struct venice_amp_mode *mode, const struct venice_quiet_guard *guard)
{
	mode->r4008 = UINT32_MAX;
	mode->valid = venice_adsp_read_mode_reg(s, addr, VENICE_CS35L43_MODE_A, &mode->r7400, guard) &&
	    venice_adsp_read_mode_reg(s, addr, VENICE_CS35L43_MODE_B, &mode->r4008, guard);
}

static void
venice_adsp_report_mode(const char *tag, uint32_t side, const struct venice_amp_mode *mode)
{
	tell("VENICE-ADSP-US: tag=%s addr=0x%x r7400=0x%x r4008=0x%x bits=%u/%u ok=%u\n",
	    tag, side == 0u ? VENICE_CS35L43_TOP_ADDR : VENICE_CS35L43_BOT_ADDR,
	    mode->r7400, mode->r4008, mode->valid ? (mode->r7400 & 1u) : 2u,
	    mode->valid ? ((mode->r4008 >> 16) & 1u) : 2u, mode->valid ? 1u : 0u);
}

static void
venice_adsp_first_drain(struct venice_adsp_i2c3_session *s, const struct venice_amp_idle *a,
    const struct venice_quiet_guard *guard)
{
	struct venice_amp_quiet *q = &v_graph.quiet;
	const struct venice_pcm_audit *pcm = &v_graph.pcm_audit;
	/* Both-channel zero tail in submitted source frames. The existing
	 * audit excludes end padding. A previous burst can only extend this
	 * count across the idle boundary, so clamp to the current run. */
	q->tail = pcm->zero_run_l < pcm->zero_run_r ? pcm->zero_run_l : pcm->zero_run_r;
	if (q->tail > a->frames) q->tail = a->frames;
	q->global[0] = q->global[1] = q->block[0] = q->block[1] = UINT32_MAX;
	for (uint32_t i = 0u; i < 2u; ++i)
		q->mode[i].r7400 = q->mode[i].r4008 = UINT32_MAX;
	for (uint32_t i = 0u; i < 2u; ++i) {
		uint8_t addr = i ? VENICE_CS35L43_BOT_ADDR : VENICE_CS35L43_TOP_ADDR;
		venice_adsp_read_mode(s, addr, &q->mode[i], guard);
		if (!q->mode[i].valid) return;
	}
	for (uint32_t i = 0u; i < 2u; ++i) {
		uint8_t addr = i ? VENICE_CS35L43_BOT_ADDR : VENICE_CS35L43_TOP_ADDR;
		if (!venice_adsp_read_mode_reg(s, addr, VENICE_CS35L43_REG_GLOBAL_EN, &q->global[i], guard) ||
		    !venice_adsp_read_mode_reg(s, addr, VENICE_CS35L43_REG_BLK_EN, &q->block[i], guard)) return;
	}
	q->valid = true;
}

static bool
venice_adsp_read_idle_irq(struct venice_amp_idle *a, uint64_t head, uint32_t kick)
{
	/* Reuse the already-owned FIFO session only. In particular never
	 * toggle reset, set up a fresh controller or use GPIO bit-banging.
	 * A failed transaction stops observation for this graph. */
	struct venice_adsp_i2c3_session *s = &v_audible.i2c3;
	a->irq_top = a->irq_bottom = 0xffffffffu;
	if (!v_audible_allowed || !v_audible.active || !s->open || s->use_bb ||
	    !v_audible.top_unmuted || !v_audible.bot_unmuted ||
	    __atomic_load_n(&v_graph.feeder_stop, __ATOMIC_ACQUIRE)) return false;
	const struct venice_quiet_guard guard = {
		.start = now_us(),
		.head = head,
		.kick = kick
	};
	uint64_t t0 = guard.start;
	bool ok = !venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false,
	    VENICE_CS35L43_TOP_ADDR, VENICE_CS35L43_REG_IRQ1_STAT2, &a->irq_top) &&
	    !__atomic_load_n(&v_graph.feeder_stop, __ATOMIC_ACQUIRE) &&
	    !venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false,
	    VENICE_CS35L43_BOT_ADDR, VENICE_CS35L43_REG_IRQ1_STAT2, &a->irq_bottom);
	a->io_us = (uint32_t)(now_us() - t0);
	ok = ok && a->irq_top != UINT32_MAX && a->irq_bottom != UINT32_MAX;
	if (ok && v_graph.amp_idle_count == 0u) {
		venice_adsp_first_drain(s, a, &guard);
		v_graph.quiet.us = (uint32_t)(now_us() - t0);
	}
	return ok;
}

/* v69: The exact signed-off local WMFW has six read-only, volatile XM
 * controls (type=5, width=4, flags=5). See verify_wmfw.py. The underlying
 * driver issues a raw read for enabled volatile controls while running.
 * Use only the two existing non-streaming points, never the idle worker.
 * No cache writes, IRQ acknowledgements, boot/volume/route decisions or retries. */
static VENICE_CS35_COLD void
venice_adsp_halo_counts(struct venice_adsp_i2c3_session *s, const char *tag, uint8_t addr)
{
	if (s->use_bb || !s->open || v_graph.mi_wire != 4u || v_graph.tone_mode ||
	    !v_audible.dsp_active[0] || !v_audible.dsp_active[1] ||
	    __atomic_load_n(&v_graph.feeder_runs, __ATOMIC_ACQUIRE) ||
	    (strcmp(tag, "post_wr") && strcmp(tag, "pre_stop"))) return;
	const struct venice_cs35_alg_entry *as =
	    venice_cs35_find_alg(&v_cs35_dsp, VENICE_CS35L43_ALG_AUDIO_SYSTEM);
	const struct venice_cs35_alg_entry *ae =
	    venice_cs35_find_alg(&v_cs35_dsp, VENICE_CS35L43_ALG_AUDIO_SYS_EXT);
	if (!as || !ae || as->xm_base != 0x40cu || as->xm_size != 30u ||
	    ae->xm_base != 0x479u || ae->xm_size != 59u) return;
	const uint32_t ext = VENICE_CS35L43_REG_XM_UNPK_BASE + 4u * ae->xm_base;
	const uint32_t regs[6] = {
		v_cs35_dsp.clock_ok_reg, v_cs35_dsp.fw_err_reg,
		ext + 22u * 4u, ext + 28u * 4u, ext + 29u * 4u, ext + 38u * 4u
	};
	if (regs[0] != 0x02801058u || regs[1] != 0x02801070u) return;
	uint32_t c[6] = { 0 }, valid = 0u;
	uint64_t start = now_us();
	for (uint32_t i = 0; i < 6u; ++i) {
		/* A slow previous read precludes another transaction. A single
		 * in-flight transaction still has the existing bus timeout. */
		if (now_us() - start >= 3000u) break;
		uint32_t word = UINT32_MAX;
		if (venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr, regs[i], &word) != NULL ||
		    word > 0x00ffffffu) break;
		c[i] = word;
		valid |= 1u << i;
	}
	uint64_t elapsed = now_us() - start;
	tell("VENICE-ADSP-HCNT: tag=%s s=%u valid=%x clk=%x err=%x init=%x over=%x bad=%x sync=%x us=%u\n",
	    tag, addr == VENICE_CS35L43_BOT_ADDR ? 1u : 0u, valid, c[0], c[1], c[2], c[3], c[4], c[5],
	    elapsed > UINT32_MAX ? UINT32_MAX : (uint32_t)elapsed);
}

static VENICE_CS35_COLD uint32_t
venice_adsp_cs35l43_dump_one(struct venice_adsp_i2c3_session *s, const char *tag, uint8_t addr)
{
	uint32_t irq1 = 0xffffffffu, irq2 = 0xffffffffu, irq3 = 0xffffffffu, irq4 = 0xffffffffu;
	uint32_t pmc = 0xffffffffu, pwr = 0xffffffffu, ge = 0xffffffffu, be = 0xffffffffu, pc3 = 0xffffffffu;
	uint32_t pll = 0xffffffffu, sr = 0xffffffffu, fsm = 0xffffffffu;
	uint32_t asp_en = 0xffffffffu, asp_c2 = 0xffffffffu, asp_d1 = 0xffffffffu;
	uint32_t asp_d5 = 0xffffffffu, asp_f1 = 0xffffffffu, asp_f5 = 0xffffffffu;
	uint32_t dac = 0xffffffffu, vol = 0xffffffffu, bst = 0xffffffffu;
	uint32_t vpbr = 0xffffffffu, ampc = 0xffffffffu, gn = 0xffffffffu;

	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_STAT, &irq1);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_STAT2, &irq2);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_STAT3, &irq3);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_STAT4, &irq4);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_PWRMGT_CTL, &pmc);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_PWRMGT_STS, &pwr);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_GLOBAL_EN, &ge);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_BLK_EN, &be);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_PWR_CTRL3, &pc3);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_PLL_CLK_CTRL, &pll);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_SAMPLE_RATE, &sr);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_FS_MON, &fsm);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_ASP_EN1, &asp_en);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_ASP_CTRL2, &asp_c2);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_ASP_DATA1, &asp_d1);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_ASP_DATA5, &asp_d5);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_ASP_FRAME1, &asp_f1);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_ASP_FRAME5, &asp_f5);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_DACPCM1_IN, &dac);
	if (v_graph.mi_wire >= 3u && !s->use_bb) {
		/* Vendor cs35l43_readable_reg switch .rodata+0xa388 permits
		 * all three selectors. Read only on the existing post_wr and
		 * pre_stop snapshots. Values describe routing, not DSP health. */
		uint32_t high = 0xffffffffu, rx1 = 0xffffffffu, rx2 = 0xffffffffu;
		bool ok = !venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false,
		    addr, VENICE_CS35L43_REG_DACPCM2_IN, &high) &&
		    !venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false,
		    addr, VENICE_CS35L43_REG_DSP_RX1_SRC, &rx1) &&
		    !venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false,
		    addr, VENICE_CS35L43_REG_DSP_RX2_SRC, &rx2);
		struct venice_amp_mode mode = { .r7400 = UINT32_MAX, .r4008 = UINT32_MAX };
		if (ok) venice_adsp_read_mode(s, addr, &mode, NULL);
		venice_adsp_report_mode(tag, addr == VENICE_CS35L43_BOT_ADDR, &mode);
		/* Only post_wr / pre_stop, outside normal playback. Firmware
		 * identity and speaker protection cannot be inferred from EN. */
		uint32_t core = UINT32_MAX;
		bool core_ok = mode.valid && venice_adsp_read_mode_reg(s, addr,
		    VENICE_CS35L43_REG_HALO_CORE_CTL, &core, NULL);
		if (core_ok && core == 0x81u && dac == VENICE_CS35L43_DAC_SRC_DSP &&
		    ge == 1u && be == 0x3321u && (irq3 & VENICE_CS35L43_IRQ3_MPU_ERR) == 0u)
			venice_adsp_halo_counts(s, tag, addr);
		tell("VENICE-ADSP-HALO: tag=%s addr=0x%x ctl=0x%x en=%u bit9=%u ok=%u\n",
		    tag, addr, core, core_ok ? core & 1u : 2u,
		    core_ok ? ((core >> 9) & 1u) : 2u, core_ok ? 1u : 0u);
		tell("VENICE-ADSP-ROUTE: tag=%s addr=0x%x pcm=0x%x high=0x%x dsp_rx=(0x%x,0x%x) ok=%u\n",
		    tag, addr, dac, high, rx1, rx2,
		    ok && dac != 0xffffffffu && high != 0xffffffffu && rx1 != 0xffffffffu && rx2 != 0xffffffffu ? 1u : 0u);
	}
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_DIG_PCM_VOL, &vol);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_BST_VPBR_CFG, &bst);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_VPBR_CONFIG, &vpbr);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_AMP_CTRL, &ampc);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_AMP_GAIN, &gn);

	tell("VENICE-ADSP-CODEC-STS: tag=%s addr=0x%x irq=[0x%x,0x%x,0x%x,0x%x] pmc=0x%x pwr=0x%x ge=0x%x be=0x%x pc3=0x%x pll=0x%x sr=0x%x fsm=0x%x\n",
	    tag, addr, irq1, irq2, irq3, irq4, pmc, pwr, ge, be, pc3, pll, sr, fsm);
	tell("VENICE-ADSP-CODEC-DAT: tag=%s addr=0x%x asp=[0x%x,0x%x,0x%x,0x%x,0x%x,0x%x] dac=0x%x vol=0x%x bst=0x%x vpbr=0x%x ampc=0x%x gn=0x%x\n",
	    tag, addr, asp_en, asp_c2, asp_d1, asp_d5, asp_f1, asp_f5, dac, vol, bst, vpbr, ampc, gn);

	uint32_t p2034 = 0xffffffffu, p2084 = 0xffffffffu;
	uint32_t bst_v = 0xffffffffu, bst_c = 0xffffffffu, bst_i = 0xffffffffu;
	uint32_t a4804 = 0xffffffffu, a4810 = 0xffffffffu;
	uint32_t r6010 = 0xffffffffu, r6200 = 0xffffffffu;
	uint32_t r7424 = 0xffffffffu, r7404 = 0xffffffffu, r3850 = 0xffffffffu;
	uint32_t m1 = 0xffffffffu, m2 = 0xffffffffu, m3 = 0xffffffffu;
	uint32_t h1 = 0xffffffffu, h2 = 0xffffffffu;
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_PWR_ERR_STS, &p2034);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_PATCH_PWR, &p2084);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_BST_VCTRL, &bst_v);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_BST_CTL, &bst_c);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_BST_IPK, &bst_i);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_ASP_CTRL1, &a4804);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_SP_FRAME_TX_SLOT, &a4810);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_PCM_CFG_6010, &r6010);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_PCM_CFG_6200, &r6200);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_ERRATA_7424, &r7424);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_ERRATA_7404, &r7404);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_ERRATA_3850, &r3850);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_MASK1, &m1);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_MASK2, &m2);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_IRQ1_MASK3, &m3);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_HALO_12004, &h1);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, s->use_bb, addr, VENICE_CS35L43_REG_HALO_12008, &h2);
	tell("VENICE-ADSP-CODEC-EX2: tag=%s addr=0x%x p2034=0x%x p2084=0x%x bst_r=[0x%x,0x%x,0x%x] "
	    "a4804=0x%x a4810=0x%x r6010=0x%x r6200=0x%x r7424=0x%x r7404=0x%x r3850=0x%x msk=[0x%x,0x%x,0x%x] h12=[0x%x,0x%x]\n",
	    tag, addr, p2034, p2084, bst_v, bst_c, bst_i, a4804, a4810, r6010, r6200, r7424, r7404, r3850, m1, m2, m3, h1, h2);
	return irq1;
}

static void
venice_adsp_audible_set_rx_slot(uint32_t slot)
{
	uint32_t val = (slot & 7u) | (((slot + 1u) & 7u) << 8);
	if (!v_audible_allowed || !v_audible.active || !v_audible.i2c3.open) {
		return;
	}
	if (v_audible.top_unmuted) {
		(void)venice_adsp_cs35l43_rmw32(&v_audible.i2c3.i2c, &v_audible.i2c3.sv, v_audible.i2c3.use_bb,
		    VENICE_CS35L43_TOP_ADDR, VENICE_CS35L43_REG_ASP_DATA5, 0x00000707u, val);
	}
	if (v_audible.bot_unmuted) {
		(void)venice_adsp_cs35l43_rmw32(&v_audible.i2c3.i2c, &v_audible.i2c3.sv, v_audible.i2c3.use_bb,
		    VENICE_CS35L43_BOT_ADDR, VENICE_CS35L43_REG_ASP_DATA5, 0x00000707u, val);
	}
}

static void
venice_adsp_audible_dump_state(const char *tag)
{
	if (!v_audible_allowed || !v_audible.active || !v_audible.i2c3.open) {
		return;
	}
	venice_adsp_lpi_sample_io(tag);
	if (v_audible.top_unmuted) {
		v_audible.pdn_before[0] = venice_adsp_cs35l43_dump_one(&v_audible.i2c3, tag, VENICE_CS35L43_TOP_ADDR);
	}
	if (v_audible.bot_unmuted) {
		v_audible.pdn_before[1] = venice_adsp_cs35l43_dump_one(&v_audible.i2c3, tag, VENICE_CS35L43_BOT_ADDR);
	}
	/* Arm exclusively at orderly final teardown, after the feeder has
	 * stopped. Reuse its snapshot rather than reading IRQ1 again. */
	v_audible.pdn_probe = v_graph.mi_wire >= 3u && v_audible.top_unmuted &&
	    v_audible.bot_unmuted && !v_audible.i2c3.use_bb &&
	    !__atomic_load_n(&v_graph.feeder_runs, __ATOMIC_ACQUIRE) &&
	    __atomic_load_n(&v_graph.feeder_stop, __ATOMIC_ACQUIRE) &&
	    !strcmp(tag, "pre_stop");
}

/* Vendor cs35l43_main_amp_event, 0xea18..0xea30: read IRQ1 (0x10010)
 * and test bit 16 after powering down. This observer never acknowledges
 * W1C bits, changes control registers or retries failed bus transactions.
 * Non-panic orderly shutdown only: poll ~1 ms up to 60 rounds (65 ms start
 * budget) with early exit once both amplifiers report PDN_DONE, then read
 * the 6 static control registers once outside the loop. */
#define VENICE_CS35L43_PDN_DONE 0x00010000u
#define VENICE_PDN_ROUNDS 60u
#define VENICE_PDN_START_LIMIT_US 65000u
struct venice_pdn_result {
	uint32_t irq, polls, ge, be, asp, irq_us;
};

static bool
venice_adsp_pdn_read(struct venice_adsp_i2c3_session *s, uint64_t start,
    uint8_t addr, uint32_t reg, uint32_t *value)
{
	if (now_us() - start >= VENICE_PDN_START_LIMIT_US) return false;
	return venice_adsp_read_mode_reg(s, addr, reg, value, NULL);
}

static void
venice_adsp_pdn_observe(struct venice_adsp_i2c3_session *s)
{
	const uint8_t addr[2] = { VENICE_CS35L43_TOP_ADDR, VENICE_CS35L43_BOT_ADDR };
	struct venice_pdn_result result[2] = {
		{ UINT32_MAX, 0u, UINT32_MAX, UINT32_MAX, UINT32_MAX, 0u },
		{ UINT32_MAX, 0u, UINT32_MAX, UINT32_MAX, UINT32_MAX, 0u }
	};
	uint64_t start = now_us();
	uint32_t elapsed;
	bool complete = false;
	for (uint32_t round = 0; round < VENICE_PDN_ROUNDS; ++round) {
		if (now_us() - start >= VENICE_PDN_START_LIMIT_US - 1000u) break;
		sleep_ms(1);
		complete = true;
		for (uint32_t i = 0; i < 2u; ++i) {
			struct venice_pdn_result *r = &result[i];
			if (r->polls && (r->irq & VENICE_CS35L43_PDN_DONE)) continue;
			if (!venice_adsp_pdn_read(s, start, addr[i], VENICE_CS35L43_REG_IRQ1_STAT,
			    &r->irq)) goto report;
			r->irq_us = (uint32_t)(now_us() - start);
			r->polls++;
			if (!(r->irq & VENICE_CS35L43_PDN_DONE)) complete = false;
		}
		if (complete) break;
	}
	for (uint32_t i = 0; i < 2u; ++i) {
		struct venice_pdn_result *r = &result[i];
		if (!venice_adsp_pdn_read(s, start, addr[i], VENICE_CS35L43_REG_GLOBAL_EN, &r->ge) ||
		    !venice_adsp_pdn_read(s, start, addr[i], VENICE_CS35L43_REG_BLK_EN, &r->be) ||
		    !venice_adsp_pdn_read(s, start, addr[i], VENICE_CS35L43_REG_ASP_EN1, &r->asp)) goto report;
	}
report:
	elapsed = (uint32_t)(now_us() - start);
	for (uint32_t i = 0; i < 2u; ++i) {
		const struct venice_pdn_result *r = &result[i];
		const uint32_t pre = v_audible.pdn_before[i];
		bool fresh = pre != UINT32_MAX && !(pre & VENICE_CS35L43_PDN_DONE) &&
		    r->polls && r->irq != UINT32_MAX && (r->irq & VENICE_CS35L43_PDN_DONE);
		bool off = !(r->ge & 1u) && !(r->be & 1u) && r->asp == 0u;
		tell("VENICE-ADSP-PDN: addr=0x%x pre=0x%x irq=0x%x fresh=%u ge=0x%x be=0x%x asp=0x%x ok=%u n=%u us=%u irq_us=%u\n",
		    (uint32_t)addr[i], pre, r->irq, fresh ? 1u : 0u, r->ge, r->be, r->asp,
		    fresh && off ? 1u : 0u, r->polls, elapsed, r->irq_us);
	}
}

static VENICE_CS35_COLD void
venice_adsp_audible_cleanup(bool quiesce)
{
	static const uint32_t lpi_pins[4] = { 10u, 11u, 15u, 16u };

	if (!v_audible.active) {
		return;
	}
	if (!quiesce && v_audible.i2c3.open) {
		if (v_audible.top_unmuted) {
			venice_adsp_cs35l43_mute_one(&v_audible.i2c3, VENICE_CS35L43_TOP_ADDR);
			v_audible.top_unmuted = false;
		} else if (v_audible.ng_dirty[0]) {
			venice_adsp_cs35l43_restore_ng(&v_audible.i2c3, VENICE_CS35L43_TOP_ADDR, 0u);
		}
		if (v_audible.bot_unmuted) {
			venice_adsp_cs35l43_mute_one(&v_audible.i2c3, VENICE_CS35L43_BOT_ADDR);
			v_audible.bot_unmuted = false;
		} else if (v_audible.ng_dirty[1]) {
			venice_adsp_cs35l43_restore_ng(&v_audible.i2c3, VENICE_CS35L43_BOT_ADDR, 1u);
		}
		/* The pre-existing stop operations for *both* amplifiers always
		 * precede every extra read. No observations on the panic path. */
		if (v_audible.pdn_probe) {
			v_audible.pdn_probe = false;
			venice_adsp_pdn_observe(&v_audible.i2c3);
		}
	} else {
		v_audible.top_unmuted = false;
		v_audible.bot_unmuted = false;
		v_audible.ng_dirty[0] = false;
		v_audible.ng_dirty[1] = false;
		v_audible.dsp_active[0] = false;
		v_audible.dsp_active[1] = false;
	}
	venice_adsp_i2c3_close(&v_audible.i2c3, quiesce);
	if (v_audible.lpi_map_va != 0) {
		if (v_audible.lpi_saved) {
			for (uint32_t i = 0u; i < 4u; i++) {
				vm_offset_t pva = v_audible.lpi_map_va + lpi_pins[i] * VENICE_ADSP_LPI_GPIO_STRIDE;
				wr(pva + VENICE_ADSP_LPI_CFG_OFF, v_audible.lpi_orig_ctl[i]);
				wr(pva + VENICE_ADSP_LPI_IO_OFF, v_audible.lpi_orig_io[i]);
			}
			v_audible.lpi_saved = false;
		}
		if (!quiesce) {
			venice_adsp_unmap(v_audible.lpi_map_va, v_audible.lpi_map_sz);
		}
		v_audible.lpi_map_va = 0;
		v_audible.lpi_map_sz = 0;
	}
	v_audible.active = false;
	v_audible_allowed = false;
}

static void
venice_adsp_codec_probe(uint32_t mode)
{
	uint32_t do_codec = 1;
	uint32_t do_rst = (mode >= 3u) ? 1u : 0u;

	PE_parse_boot_argn("adsp_codec", &do_codec, sizeof(do_codec));
	if (do_codec == 0) {
		tell("VENICE-ADSP: codec=cs35l43(bus=i2c3@0xa8c000,tdm=quin_lpi_i2s1,skip=bootarg)\n");
		return;
	}
	PE_parse_boot_argn("adsp_codec_rst", &do_rst, sizeof(do_rst));

	struct venice_adsp_i2c3_session s;
	uint32_t rst_top = 0u, rst_bot = 0u, rst_top_post = 0u, rst_bot_post = 0u;
	const char *skip_reason = NULL;
	const char *top_st = "skip", *bot_st = "skip";
	uint32_t top_id = 0u, top_rev = 0u, bot_id = 0u, bot_rev = 0u;
	uint32_t top_pll = 0u, top_gpio = 0u, bot_pll = 0u, bot_gpio = 0u;
	bool top_ex = false, bot_ex = false;

	if (!venice_adsp_i2c3_open(&s, do_rst != 0u, &rst_top, &rst_bot, &rst_top_post, &rst_bot_post, &skip_reason)) {
		tell("VENICE-ADSP: codec=cs35l43(bus=i2c3@0xa8c000,tdm=quin_lpi_i2s1) rst=(g142:%u,g159:%u) skip=%s\n",
		    rst_top, rst_bot, skip_reason != NULL ? skip_reason : "unknown");
		return;
	}

	const char *e0 = venice_adsp_cs35l43_read32(&s.i2c, &s.sv, s.use_bb, VENICE_CS35L43_TOP_ADDR, VENICE_CS35L43_REG_DEVID, &top_id);
	if (e0 == NULL) {
		const char *e0r = venice_adsp_cs35l43_read32(&s.i2c, &s.sv, s.use_bb, VENICE_CS35L43_TOP_ADDR, VENICE_CS35L43_REG_REVID, &top_rev);
		top_st = e0r == NULL ? "ok" : e0r;
		if (e0r == NULL && top_id == VENICE_CS35L43_DEVID_VAL &&
		    venice_adsp_cs35l43_read32(&s.i2c, &s.sv, s.use_bb, VENICE_CS35L43_TOP_ADDR, VENICE_CS35L43_REG_PLL_CLK_CTRL, &top_pll) == NULL &&
		    venice_adsp_cs35l43_read32(&s.i2c, &s.sv, s.use_bb, VENICE_CS35L43_TOP_ADDR, VENICE_CS35L43_REG_GPIO_CTRL, &top_gpio) == NULL) {
			top_ex = true;
		}
	} else {
		top_st = e0;
	}

	const char *e1 = venice_adsp_cs35l43_read32(&s.i2c, &s.sv, s.use_bb, VENICE_CS35L43_BOT_ADDR, VENICE_CS35L43_REG_DEVID, &bot_id);
	if (e1 == NULL) {
		const char *e1r = venice_adsp_cs35l43_read32(&s.i2c, &s.sv, s.use_bb, VENICE_CS35L43_BOT_ADDR, VENICE_CS35L43_REG_REVID, &bot_rev);
		bot_st = e1r == NULL ? "ok" : e1r;
		if (e1r == NULL && bot_id == VENICE_CS35L43_DEVID_VAL &&
		    venice_adsp_cs35l43_read32(&s.i2c, &s.sv, s.use_bb, VENICE_CS35L43_BOT_ADDR, VENICE_CS35L43_REG_PLL_CLK_CTRL, &bot_pll) == NULL &&
		    venice_adsp_cs35l43_read32(&s.i2c, &s.sv, s.use_bb, VENICE_CS35L43_BOT_ADDR, VENICE_CS35L43_REG_GPIO_CTRL, &bot_gpio) == NULL) {
			bot_ex = true;
		}
	} else {
		bot_st = e1;
	}

	const char *mode_str = s.mode_str;
	venice_adsp_i2c3_close(&s, false);

	if (do_rst != 0u) {
		tell("VENICE-ADSP: codec=cs35l43(bus=i2c3@0xa8c000,tdm=quin_lpi_i2s1) rst=(g142:%u->%u,g159:%u->%u) mode=%s "
		    "top=(0x40:%s,id=0x%08x,rev=0x%08x) bot=(0x41:%s,id=0x%08x,rev=0x%08x)\n",
		    rst_top, rst_top_post, rst_bot, rst_bot_post, mode_str,
		    top_st, top_id, top_rev, bot_st, bot_id, bot_rev);
	} else {
		tell("VENICE-ADSP: codec=cs35l43(bus=i2c3@0xa8c000,tdm=quin_lpi_i2s1) rst=(g142:%u,g159:%u) mode=%s "
		    "top=(0x40:%s,id=0x%08x,rev=0x%08x) bot=(0x41:%s,id=0x%08x,rev=0x%08x)\n",
		    rst_top, rst_bot, mode_str, top_st, top_id, top_rev, bot_st, bot_id, bot_rev);
	}
	if (top_ex || bot_ex) {
		tell("VENICE-ADSP-CODEC-EX: top=(ex=%u,pll=0x%08x,gctl=0x%08x) bot=(ex=%u,pll=0x%08x,gctl=0x%08x)\n",
		    top_ex ? 1u : 0u, top_pll, top_gpio, bot_ex ? 1u : 0u, bot_pll, bot_gpio);
	}
}

#include "venice_adsp_pil.h"

static VENICE_CS35_COLD void
venice_adsp_probe_inner(const struct hakios_board *board, uint32_t mode, bool allow_defer)
{
	uint64_t smem_pa = board != NULL && board->ipc.smem != 0 ? board->ipc.smem : VENICE_SMEM_PHYS;
	uint32_t smem_sz = board != NULL && board->ipc.smem_size != 0 ? board->ipc.smem_size : VENICE_SMEM_SIZE;
	uint32_t cdb_pa = board != NULL && board->rpmh.cmd_db != 0 ? board->rpmh.cmd_db : VENICE_CMD_DB_PHYS;
	uint32_t cdb_sz = board != NULL && board->rpmh.cmd_db_size != 0 ? board->rpmh.cmd_db_size : VENICE_CMD_DB_SIZE;
	uint32_t qmp_pa = board != NULL && board->ipc.aoss != 0 ? board->ipc.aoss : VENICE_AOSS_QMP_PHYS;
	uint32_t ipcc_pa = board != NULL && board->ipc.ipcc != 0 ? board->ipc.ipcc : VENICE_IPCC_PHYS;
	uint32_t do_qmp = 0;

	PE_parse_boot_argn("adsp_qmp", &do_qmp, sizeof(do_qmp));

	int tz_avail = 0, tz_audio_fast = 0, tz_audio_slow = 0;
	venice_adsp_tz_probe(&tz_avail, &tz_audio_fast, &tz_audio_slow);

	vm_offset_t cdb_map_va = 0;
	uint32_t cdb_map_sz = 0;
	const volatile uint32_t *cdb32 = (const volatile uint32_t *)venice_adsp_map_unmappable(
	    cdb_pa, cdb_sz, VM_WIMG_WCOMB, &cdb_map_va, &cdb_map_sz);
	bool cdb_ok = (cdb32 != NULL && cdb_sz >= 8u && cdb32[1] == 0x0c0330dbu);
	venice_adsp_unmap(cdb_map_va, cdb_map_sz);

	char qmp_str[64];
	if (do_qmp != 0) {
		vm_offset_t qmp_map_va = 0;
		uint32_t qmp_map_sz = 0;
		vm_offset_t qmp_va = venice_adsp_map_unmappable(
		    qmp_pa, VENICE_AOSS_QMP_SIZE, VM_WIMG_IO, &qmp_map_va, &qmp_map_sz);
		uint32_t qmp_magic = qmp_va != 0 ? rd(qmp_va + QMP_MAGIC) : 0;
		uint32_t qmp_ver = qmp_va != 0 ? rd(qmp_va + QMP_VERSION) : 0;
		uint32_t qmp_their_link = qmp_va != 0 ? rd(qmp_va + QMP_THEIR_LINK) : 0;
		uint32_t qmp_our_link = qmp_va != 0 ? rd(qmp_va + QMP_OUR_LINK) : 0;
		uint32_t qmp_their_ch = qmp_va != 0 ? rd(qmp_va + QMP_THEIR_CHANNEL) : 0;
		uint32_t qmp_our_ch = qmp_va != 0 ? rd(qmp_va + QMP_OUR_CHANNEL) : 0;
		venice_adsp_unmap(qmp_map_va, qmp_map_sz);
		snprintf(qmp_str, sizeof(qmp_str),
		    "(magic=0x%08x,ver=%u,t=0x%x/0x%x,o=0x%x/0x%x)",
		    qmp_magic, qmp_ver, qmp_their_link, qmp_their_ch, qmp_our_link, qmp_our_ch);
	} else {
		snprintf(qmp_str, sizeof(qmp_str), "skip");
	}

	vm_offset_t ipcc_map_va = 0;
	uint32_t ipcc_map_sz = 0;
	vm_offset_t ipcc_va = venice_adsp_map_unmappable(
	    ipcc_pa, VENICE_IPCC_SIZE, VM_WIMG_IO, &ipcc_map_va, &ipcc_map_sz);
	uint32_t ipcc_ver = ipcc_va != 0 ? rd(ipcc_va + VENICE_IPCC_REG_VER) : 0;

	vm_offset_t smem_map_va = 0;
	uint32_t smem_map_sz = 0;
	const volatile uint8_t *smem_va = (const volatile uint8_t *)venice_adsp_map_unmappable(
	    smem_pa, smem_sz, VM_WIMG_WCOMB, &smem_map_va, &smem_map_sz);
	struct hakios_smem sm = { smem_va, smem_sz };
	struct smem_table toc;
	struct smem_partition prt;
	uint32_t cacheline = 0, part_sz = 0, part_off = 0, items_cnt = 0;
	bool toc_ok = false, prt_ok = false;

	bzero(&toc, sizeof(toc));
	bzero(&prt, sizeof(prt));
	if (smem_va != NULL && smem_sz >= SMEM_TABLE_SIZE &&
	    hakios_smem_peek(&sm, smem_sz - SMEM_TABLE_SIZE, &toc, sizeof(toc)) &&
	    memcmp(toc.magic, "$TOC", 4) == 0) {
		toc_ok = true;
		part_off = hakios_smem_partition(&sm, SMEM_US, SMEM_ADSP, &cacheline, &part_sz);
		if (part_off != 0 && hakios_smem_peek(&sm, part_off, &prt, sizeof(prt))) {
			static struct smem_item found[64];
			prt_ok = true;
			items_cnt = hakios_smem_items(&sm, part_off, cacheline, found, 64);
		}
	}

	uint32_t smp_theirs_sz = 0, smp_theirs_at = smem_va != NULL ? hakios_smem_item(&sm, SMEM_US, SMEM_ADSP, ITEM_SMP2P_THEIRS, &smp_theirs_sz) : 0;
	uint32_t smp_ours_sz = 0, smp_ours_at = smem_va != NULL ? hakios_smem_item(&sm, SMEM_US, SMEM_ADSP, ITEM_SMP2P_OURS, &smp_ours_sz) : 0;
	uint32_t glink_desc_sz = 0, glink_desc_at = smem_va != NULL ? hakios_smem_item(&sm, SMEM_US, SMEM_ADSP, ITEM_GLINK_DESCRIPTOR, &glink_desc_sz) : 0;
	uint32_t glink_our_sz = 0, glink_our_at = smem_va != NULL ? hakios_smem_item(&sm, SMEM_US, SMEM_ADSP, ITEM_GLINK_OUR_QUEUE, &glink_our_sz) : 0;
	uint32_t glink_their_sz = 0, glink_their_at = smem_va != NULL ? hakios_smem_item(&sm, SMEM_US, SMEM_ADSP, ITEM_GLINK_THEIR_QUEUE, &glink_their_sz) : 0;
	uint32_t crash_sz = 0, crash_at = smem_va != NULL ? hakios_smem_item(&sm, SMEM_US, SMEM_ADSP, ITEM_CRASH_REASON, &crash_sz) : 0;

	struct smp2p smp_in;
	bool smp_in_ok = false;
	uint32_t smp_in_state = 0;
	bzero(&smp_in, sizeof(smp_in));
	if (smp_theirs_at != 0 && smp_theirs_sz >= sizeof(smp_in) &&
	    hakios_smem_peek(&sm, smp_theirs_at, &smp_in, sizeof(smp_in)) && smp_in.magic == SMP2P_MAGIC) {
		int idx;
		smp_in_ok = true;
		idx = smp2p_entry(&smp_in, "slave-kernel");
		if (idx >= 0) {
			smp_in_state = smp_in.entry[idx].value;
		} else if (smp_in.valid > 0) {
			smp_in_state = smp_in.entry[0].value;
		}
	}

	char crash_txt[52];
	crash_txt[0] = '\0';
	if (crash_at != 0 && crash_sz > 0) {
		uint32_t cpy = crash_sz < 48u ? crash_sz : 48u;
		char raw[50];
		bzero(raw, sizeof(raw));
		if (hakios_smem_peek(&sm, crash_at, raw, cpy)) {
			printable(raw, sizeof(raw), raw, cpy);
			if (raw[0] != '\0') {
				snprintf(crash_txt, sizeof(crash_txt), ":%s", raw);
			}
		}
	}

	uint32_t gmarks[4] = { 0, 0, 0, 0 };
	bool glink_ok = false;
	char rx_peek[96];
	rx_peek[0] = '-';
	rx_peek[1] = '\0';
	if (glink_desc_at != 0 && glink_desc_sz == GLINK_DESCRIPTOR_SIZE &&
	    hakios_smem_peek(&sm, glink_desc_at, gmarks, sizeof(gmarks))) {
		glink_ok = (glink_our_at != 0 && glink_their_at != 0 &&
		    glink_queues_usable(glink_our_sz, glink_their_sz));
		if (glink_ok) {
			venice_adsp_peek_rx(&sm, glink_their_at, glink_their_sz, gmarks[2], gmarks[3], rx_peek, sizeof(rx_peek));
		}
	}

	tell("VENICE-ADSP: pas=skip(xpu) tz=(avail=%d,audio=%d/%d) cmd_db=%u "
	    "qmp=%s ipcc_ver=0x%x "
	    "smem=(toc=%u,v=%u,n=%u,prt=%u,off=0x%x,sz=0x%x,items=%u) "
	    "smp2p=(in=%u,valid=%u,flags=0x%x,st=0x%x,out=%u,crash=%u%s) "
	    "glink=(ok=%u,desc=0x%x,tx=%u/%u@%u,rx=%u/%u@%u,peek=%s)\n",
	    tz_avail, tz_audio_fast, tz_audio_slow, cdb_ok ? 1u : 0u,
	    qmp_str, ipcc_ver,
	    toc_ok ? 1u : 0u, toc.version, toc.count, prt_ok ? 1u : 0u, part_off, part_sz, items_cnt,
	    smp_in_ok ? 1u : 0u, smp_in.valid, smp_in.flags, smp_in_state, smp_ours_at != 0 ? 1u : 0u,
	    crash_at != 0 ? crash_sz : 0u, crash_txt,
	    glink_ok ? 1u : 0u, glink_desc_at, gmarks[0], gmarks[1], glink_our_sz,
	    gmarks[2], gmarks[3], glink_their_sz, rx_peek);

	v_adsp.smem_va = smem_va;
	v_adsp.smem_map_va = smem_map_va;
	v_adsp.smem_map_sz = smem_map_sz;
	v_adsp.smem_sz = smem_va != NULL ? smem_sz : 0;
	v_adsp.ipcc_va = ipcc_va;
	v_adsp.ipcc_map_va = ipcc_map_va;
	v_adsp.ipcc_map_sz = ipcc_map_sz;
	v_adsp.ipcc_sz = ipcc_va != 0 ? VENICE_IPCC_SIZE : 0;
	v_adsp.glink_desc = glink_desc_at;
	v_adsp.glink_our = glink_our_at;
	v_adsp.glink_our_sz = glink_our_sz;
	v_adsp.glink_their = glink_their_at;
	v_adsp.glink_their_sz = glink_their_sz;
	__atomic_store_n(&v_adsp.tearing_down, 0u, __ATOMIC_RELEASE);

	if (mode == 2u) {
		venice_adsp_pas_and_fw_probe(board);
		venice_adsp_smem_discover(&sm, &toc, toc_ok, part_off, cacheline);
		venice_adsp_codec_probe(mode);
		venice_adsp_glink_probe(gmarks[0], gmarks[1], gmarks[2], gmarks[3], smp_in_ok, smp_in_state, glink_ok);
	} else if (mode >= 3u) {
		bool is_live = smp_in_ok && (smp_in_state & VENICE_PIL_DSP_READY) != 0u &&
		    (smp_in_state & VENICE_PIL_DSP_STOP_ACK) == 0u;
		uint32_t defer_ms = (mode >= 4u) ? VENICE_ADSP_DEFER_MS_DEF : 0u;
		PE_parse_boot_argn("adsp_defer_ms", &defer_ms, sizeof(defer_ms));
		if (defer_ms > VENICE_ADSP_DEFER_MS_MAX) {
			defer_ms = VENICE_ADSP_DEFER_MS_MAX;
		}
		if (allow_defer) {
			venice_adsp_pas_and_fw_probe(board);
			venice_adsp_codec_probe(mode);
		}
		if (allow_defer && defer_ms > 0u && !is_live &&
		    (venice_adsp_probe_fw_size(board, "adsp_dtb.mdt", NULL) == 0u ||
		     venice_adsp_probe_fw_size(board, "adsp.mdt", NULL) == 0u)) {
			venice_adsp_teardown(false);
			venice_adsp_schedule_defer(board, defer_ms, mode >= 4u);
		} else {
			venice_adsp_pil_probe(board, &sm, &toc, toc_ok, part_off, cacheline,
			    smp_in_ok, smp_in_state, mode >= 4u);
		}
	} else {
		venice_adsp_teardown(false);
	}
}

static void
venice_adsp_probe(const struct hakios_board *board, uint32_t mode)
{
	venice_adsp_probe_inner(board, mode, true);
}

#endif /* VENICE_ADSP_PROBE_CORE_H */
