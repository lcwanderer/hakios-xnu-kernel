/* SPDX-License-Identifier: APSL-2.0 */
/*
 * SM8950 ("venice", Xiaomi 18 M261DB) AudioReach minimal PCM playback graph
 * bring-up (opt-in boot-arg adsp_graph=1) and optional non-blocking audio sink
 * (adsp_sink=1):
 *   - Graph topology verified against pebble-mtp ACDB (MTP_pebble_acdb_cal.acdb)
 *     and resourcemanager_art_mtp.xml:
 *       SG 0xb0000001 (cont 0xe0000001): WR_SH_MEM_EP (0x07001000 @ 0x4001)
 *                                    -> PCM_CONVERTER (0x07001003 @ 0x4004)
 *       SG 0xb0000002 (cont 0xe0000002): -> QAIF_RX (0x0700117c @ 0x43b1,
 *                                           QAIF-QAIF_AUD-RX-1 -> CS35L43)
 *     adsp_mi=1 selects the Mi backend MFC 0x432f -> QAIF_RX 0x4a23.
 *     adsp_mi=2 selects the matching mono MFC 0x4675 -> QAIF_RX 0x49f8.
 *     adsp_mi=3 keeps mode 1 stereo but selects one ASPRX1 on each amplifier.
 *     adsp_mi=4 compares the board-specific S32 receive width against mode 3.
 *     The playback side, DMA samples and period sizes remain S16_LE.
 *   - Shared memory buffer mapped via apps_smmu@0x02e00000 (qcom,msm-audio-ion
 *     SID 0x0c01 / mask 0x80, smmu-sid-mask 0x0f -> DSP addr (1<<32)|IOVA) or
 *     bypass PA, strictly using 16 KiB aligned ml_io_map_unmappable/ml_io_unmap
 *     under hakios_smmu_lock with full restore + CB_FSR/SGFSR fault audit.
 *   - Strictly opt-in: default adsp_graph=0 leaves adsp=1..4 unchanged.
 */
#ifndef VENICE_ADSP_GRAPH_H
#define VENICE_ADSP_GRAPH_H

#include "venice_smmu_global_map.h"

#ifndef VM_WIMG_IO
#define VM_WIMG_IO                      7
#endif

extern lck_mtx_t hakios_smmu_lock;
extern bool hakios_audio_volume(uint32_t *below, bool *muted, uint32_t *generation);
extern void hakios_tl(const char *format, ...) __printflike(1, 2);
static void venice_adsp_lpi_mux_apply(uint32_t lpi_mux_mode);
static void venice_adsp_lpi_sample_io(const char *tag);
static bool venice_adsp_audible_prepare(uint32_t lpi_mux_mode, uint32_t stereo_mode);
static void venice_adsp_set_audible_allowed(bool allowed);
static void venice_adsp_audible_dump_state(const char *tag);
static void venice_adsp_audible_set_rx_slot(uint32_t slot);
static void venice_adsp_audible_cleanup(bool quiesce);
static bool venice_tail_protected(void);
static bool venice_adsp_audible_standby_one(uint32_t side);
static bool venice_adsp_audible_resume_one(uint32_t side);
static bool venice_adsp_audible_is_open(void);
static bool venice_adsp_audible_side_unmuted(uint32_t side);

/* At most four *drained* runs, no active-stream register polling.
 * IRQ1_STATUS2 is sticky and shared by the previous snapshots. Do not
 * clear it: the last change is an interval, not an event count. */
#define VENICE_AMP_IDLE_MAX 4u
/* Read-only diagnostic. Store only register values and counts. */
struct venice_amp_mode {
	uint32_t r7400, r4008;
	bool valid;
};
struct venice_amp_quiet {
	struct venice_amp_mode mode[2];
	uint32_t global[2], block[2], tail, us;
	bool valid;
};
static void venice_adsp_report_mode(const char *tag, uint32_t side, const struct venice_amp_mode *mode);
#include "venice_limit_meter.h"
struct venice_amp_idle {
	struct venice_limit_meter meter;
	uint32_t frames, peak, big, zero_drops;
	uint32_t irq_top, irq_bottom, io_us;
	bool valid;
};
static bool venice_adsp_read_idle_irq(struct venice_amp_idle *snapshot, uint64_t head, uint32_t kick);

#define VENICE_GPR_PORT_GRAPH_CLIENT    VENICE_GPR_PORT_AUDIO_PKT
#define VENICE_AR_MOD_APM               0x00000001u

/* AudioReach APM / Data commands & responses (verified in SM8950 libar-gsl.so) */
#define VENICE_APM_CMD_GRAPH_OPEN               0x01001000u
#define VENICE_APM_CMD_GRAPH_PREPARE            0x01001001u
#define VENICE_APM_CMD_GRAPH_START              0x01001002u
#define VENICE_APM_CMD_GRAPH_STOP               0x01001003u
#define VENICE_APM_CMD_GRAPH_CLOSE              0x01001004u
#define VENICE_APM_CMD_GRAPH_FLUSH              0x01001005u
#define VENICE_APM_CMD_SET_CFG                  0x01001006u
#define VENICE_APM_CMD_SHARED_MEM_MAP_REGIONS   0x0100100cu
#define VENICE_APM_CMD_SHARED_MEM_UNMAP_REGIONS 0x0100100du

#define VENICE_APM_CMD_RSP_GRAPH_OPEN           0x02001000u
#define VENICE_APM_CMD_RSP_SHMEM_MAP_REGIONS    0x02001001u

#define VENICE_DATA_CMD_WR_SHMEM_EP_MEDIA_FMT   0x04001001u
#define VENICE_DATA_CMD_WR_SHMEM_EP_DATA_V2     0x0400100au
#define VENICE_DATA_CMD_RSP_WR_MEDIA_FMT_DONE   0x05001001u
#define VENICE_DATA_CMD_RSP_WR_DATA_DONE_V2     0x05001004u

/* AudioReach subgraph / container / module / param IDs (pebble ACDB) */
#define VENICE_AR_SG_PLAYBACK           0xb0000001u
#define VENICE_AR_SG_QAIF_RX            0xb0000002u
#define VENICE_AR_CONT_PLAYBACK         0xe0000001u
#define VENICE_AR_CONT_QAIF_RX          0xe0000002u

#define VENICE_AR_MOD_WR_SHMEM_EP       0x07001000u
#define VENICE_AR_MOD_PCM_CONVERTER     0x07001003u
#define VENICE_AR_MOD_MFC               0x07001015u
#define VENICE_AR_MOD_QAIF_RX           0x0700117cu

#define VENICE_AR_IID_WR_SHMEM_EP       0x00004001u
#define VENICE_AR_IID_PCM_CONV          0x00004004u
#define VENICE_AR_IID_QAIF_RX           0x000043b1u
#define VENICE_AR_IID_MI_MFC            0x0000432fu
#define VENICE_AR_IID_MI_QAIF_RX        0x00004a23u
#define VENICE_AR_PID_MFC_OUT_FMT       0x08001024u
#define VENICE_AR_PID_MFC_104D          0x0800104du
#define VENICE_MI_BCLK_HZ               (48000u * 2u * 32u)

#define VENICE_AR_PID_CONTAINER_CFG     0x08001000u
#define VENICE_AR_PID_SUBGRAPH_CFG      0x08001001u
#define VENICE_AR_PID_MODULE_LIST_CFG   0x08001002u
#define VENICE_AR_PID_MOD_PROP          0x08001003u
#define VENICE_AR_PID_MOD_DATA_LINK     0x08001004u
#define VENICE_AR_PID_SUBGRAPH_LIST     0x08001005u
#define VENICE_AR_PID_WR_SHMEM_EP_CFG   0x0800100cu
#define VENICE_AR_PID_SG_PERF_MODE      0x0800100eu
#define VENICE_AR_PID_SG_DIRECTION      0x0800100fu
#define VENICE_AR_PID_SG_SCENARIO_ID    0x08001010u
#define VENICE_AR_PID_CONT_CAP_ID       0x08001011u
#define VENICE_AR_PID_CONT_GRAPH_POS    0x08001012u
#define VENICE_AR_PID_CONT_STACK_SZ     0x08001013u
#define VENICE_AR_PID_CONT_PROC_DOM     0x08001014u
#define VENICE_AR_PID_MOD_PORT_INFO     0x08001015u
#define VENICE_AR_PID_HW_INTF_CFG       0x08001017u
#define VENICE_AR_PID_PCM_CONV_CFG      0x0800101fu
#define VENICE_AR_PID_PCM_OUT_FMT       0x08001008u
#define VENICE_AR_PID_CONT_POS          0x080010cbu
#define VENICE_AR_PID_CONT_FRAME_INFO   0x08001174u
#define VENICE_AR_PID_CONT_HEAP         0x0800124du
#define VENICE_AR_PID_SG_HEAP_ID        0x08001374u
#define VENICE_AR_PID_SG_VOTABLE        0x08001531u
#define VENICE_AR_PID_CONT_THREAD_INFO  0x08001a9bu
#define VENICE_AR_PID_QAIF_INTF_EN_0    0x08001176u
#define VENICE_AR_PID_QAIF_INTF_EN_1    0x080013d5u
#define VENICE_AR_PID_QAIF_CFG_1        0x08001b11u
#define VENICE_AR_PID_QAIF_CFG_0        0x08001b12u
#define VENICE_AR_PID_QAIF_CFG_2        0x08001b13u
#define VENICE_AR_PID_QAIF_CFG_3        0x08001b2fu

#define VENICE_AR_MEM_POOL_SHMEM8_4K    3u
#define VENICE_AR_DATA_FMT_FIXED_POINT  1u
#define VENICE_AR_MEDIA_FMT_ID_PCM      0x09001000u

/* SM8950 apps_smmu@0x02e00000 & msm-audio-ion (SID 0x0c01 mask 0x80) */
#define VENICE_APPS_SMMU_PHYS           0x02e00000ULL
#define VENICE_AUDIO_SMMU_STREAM        0x0c01u
#define VENICE_AUDIO_SMMU_MASK          0x0080u
#define VENICE_AUDIO_SMMU_IOVA          0x10000000ULL
#define VENICE_AUDIO_SMMU_SID_BITS      (((uint64_t)(VENICE_AUDIO_SMMU_STREAM & 0xfu)) << 32)
#define VENICE_GRAPH_FRAME_BYTES        1920u   /* 10 ms @ 48 kHz stereo S16_LE */
#define VENICE_GRAPH_PCM_SLOTS          16u     /* 16 x 4 KiB DMA buffer slices (0x0000..0xffff) */
#define VENICE_GRAPH_PCM_MASK           (VENICE_GRAPH_PCM_SLOTS - 1u)
#define VENICE_GRAPH_MAX_INFLIGHT       10u     /* exact 10 x 10 ms = 100 ms max in flight (16 slots = 10 + 6 spare) */
#define VENICE_GRAPH_BUF_BYTES          81920u  /* 5 XNU 16 KiB pages (20 x 4 KiB pages): 16 PCM + 4 OOB */
#define VENICE_GRAPH_TBL_BYTES          16384u  /* 1 XNU 16 KiB page (L1/L2/L3 SMMU tables) */

/* SMMU v2 registers (matches upstream smmu.h / p3-wifi-v25 qsmmu-v500) */
#define V_SMMU_SCR0                     0x000u
#define V_SMMU_CR2                      0x010u
#define V_SMMU_IDR0                     0x020u
#define V_SMMU_IDR1                     0x024u
#define V_SMMU_SGFSR                    0x048u
#define V_SMMU_SGFSYNR1                 0x054u
#define V_SMMU_SMR(n)                   (0x800u + 4u * (n))
#define V_SMMU_S2CR(n)                  (0xc00u + 4u * (n))
#define V_SMMU_CBAR(n)                  (0x1000u + 4u * (n))
#define V_SMMU_CBA2R(n)                 (0x1800u + 4u * (n))
#define V_SMMU_CB_SCTLR                 0x000u
#define V_SMMU_CB_TCR2                  0x010u
#define V_SMMU_CB_TTBR0                 0x020u
#define V_SMMU_CB_TTBR1                 0x028u
#define V_SMMU_CB_TCR                   0x030u
#define V_SMMU_CB_MAIR0                 0x038u
#define V_SMMU_CB_MAIR1                 0x03cu
#define V_SMMU_CB_FSR                   0x058u
#define V_SMMU_CB_FAR                   0x060u
#define V_SMMU_CB_FSYNR0                0x068u
#define V_SMMU_CB_TLBIASID              0x610u
#define V_SMMU_CB_TLBSYNC               0x7f0u
#define V_SMMU_CB_TLBSTATUS             0x7f4u
#define V_SMMU_SCTLR_ON                 ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 5) | (1u << 8) | (1u << 12))
#define V_SMMU_SCTLR_BYP                (1u << 5)
#define V_SMMU_TCR_39                   (25u | (1u << 8) | (1u << 10) | (3u << 12) | (1u << 23))
#define V_SMMU_TCR2_36                  (1u | (1u << 4) | (7u << 15))
#define V_SMMU_MAIR0_VAL                0xf404ff44u
#define V_SMMU_FSR_ALL                  0xc00001feu
#define V_SMMU_CBAR_S1                  ((1u << 16) | (3u << 8) | (0xfu << 12))
#define V_SMMU_CBAR_BYPASS_S2           (1u << 16)
#define V_SMMU_MIN_FREE_CB              6u
#define V_SMMU_PTE_ATTR                 (3ULL | (1ULL << 6) | (2ULL << 8) | (1ULL << 10) | (1ULL << 11))
#define VENICE_GRAPH_OOB_OPEN_OFF       0x13800u
#define VENICE_GRAPH_OOB_CFG_OFF        0x13c00u
#define VENICE_GRAPH_OOB_SG_OFF         0x13f80u
#define VENICE_GRAPH_CFG_CAP            (16u + 288u + 24u + 24u + 32u)

/* Non-blocking sink ring for opt-in adsp_sink=1 (64 x 10 ms periods = 640 ms) */
#define VENICE_SINK_RING_PERIODS        64u
#define VENICE_SINK_PERIOD_FRAMES       480u
#define VENICE_EARPIECE_Q15_MAX         16384u /* -6.0 dB software ceiling on top CS35L43 receiver */
#define VENICE_SINK_PREROLL_FRAMES      (8u * VENICE_SINK_PERIOD_FRAMES) /* 3840 frames = 80 ms */
_Static_assert(VENICE_SINK_PERIOD_FRAMES == VENICE_ADSP_WDONE_FRAMES_PER_PERIOD,
    "WDONE frame increment must match VENICE_SINK_PERIOD_FRAMES");
#define VENICE_SINK_RING_FRAMES         (VENICE_SINK_RING_PERIODS * VENICE_SINK_PERIOD_FRAMES)
#define VENICE_SINK_PERIOD_US           ((VENICE_SINK_PERIOD_FRAMES * 1000000u) / HAKIOS_AUDIO_RATE)
#include "venice_audio_period.h"
_Static_assert(VENICE_SINK_PREROLL_FRAMES == VENICE_ZC_PREROLL_FRAMES,
    "ZC pre-roll frame count must match 8x period (3840 frames = 80 ms)");
#define VENICE_SINK_PREROLL_MIN_FRAMES  VENICE_ZC_PREROLL_MIN_FRAMES
#define VENICE_SINK_PREROLL_MAX_FRAMES  VENICE_ZC_PREROLL_MAX_FRAMES
_Static_assert(VENICE_GRAPH_PCM_SLOTS == 16u && VENICE_GRAPH_MAX_INFLIGHT == 10u,
    "adsp-v60 requires 16 PCM slots and 10 inflight periods");
_Static_assert(VENICE_GRAPH_PCM_SLOTS >= VENICE_GRAPH_MAX_INFLIGHT + 2u,
    "DMA slot ring must hold max inflight plus 2 spare guard slots");
_Static_assert(VENICE_GRAPH_PCM_SLOTS * 4096u <= VENICE_GRAPH_OOB_OPEN_OFF,
    "DMA PCM slots must not overlap OOB APM regions");
_Static_assert(VENICE_GRAPH_OOB_OPEN_OFF + 768u <= VENICE_GRAPH_OOB_CFG_OFF &&
    VENICE_GRAPH_OOB_CFG_OFF + VENICE_GRAPH_CFG_CAP <= VENICE_GRAPH_OOB_SG_OFF &&
    VENICE_GRAPH_OOB_SG_OFF + 128u <= VENICE_GRAPH_BUF_BYTES &&
    (VENICE_GRAPH_BUF_BYTES % 16384u) == 0u &&
    (VENICE_GRAPH_BUF_BYTES / 4096u) <= 512u,
    "OOB layout and SMMU L3 page count must fit cleanly inside VENICE_GRAPH_BUF_BYTES");
_Static_assert(VENICE_SINK_PREROLL_MAX_FRAMES <= VENICE_SINK_RING_FRAMES,
    "max pre-roll must fit in sink ring");
_Static_assert(VENICE_SINK_PREROLL_FRAMES >= VENICE_SINK_PREROLL_MIN_FRAMES &&
    VENICE_SINK_PREROLL_FRAMES <= VENICE_SINK_PREROLL_MAX_FRAMES,
    "default pre-roll must lie within [min, max]");

static struct {
	bool active;
	bool opened;
	bool prepared;
	bool started;
	bool mem_mapped;
	bool smmu_on;
	bool smmu_passed;
	bool smmu_skipped;
	bool sink_registered;
	bool sink_active;
	bool sink_first_nz_logged;
	bool codec_ready;
	bool feeder_runs;
	bool feeder_stop;
	uint64_t drain_until_us; /* zero: running. one: immediate stop. other: absolute cutoff */
	uint32_t stop_staged, stop_left, stop_tx, stop_done, stop_result;
	bool feeder_idle;
	bool kicker_registered;
	uint32_t zc_kick_seq;
	uint64_t zc_pull_frames;
	uint32_t zc_kicks_woken;
	uint32_t zc_kicks_skipped;
	int16_t zc_stage[VENICE_SINK_PREROLL_MAX_FRAMES * HAKIOS_AUDIO_CHANNELS];
	uint32_t preroll_frames;
	uint32_t sink_wr_err;
	uint32_t sink_vol_below;
	bool sink_vol_muted;
	uint32_t sink_vol_gen;
	uint32_t smmu_match;
	uint32_t smmu_ctx;
	uint32_t smmu_old_smr;
	uint32_t smmu_old_s2cr;
	uint32_t smmu_old_sctlr;
	uint32_t smmu_fsr;
	uint32_t smmu_pre_fsr;
	uint32_t smmu_sgfsr;
	uint32_t smmu_cr2_before;
	uint32_t smmu_cr2_after;
	uint32_t smmu_cbar;
	uint32_t smmu_cba2r;
	uint32_t smmu_sctlr;
	uint32_t smmu_smr;
	uint32_t smmu_s2cr;
	uint32_t smmu_far_lo;
	uint32_t smmu_far_hi;
	uint32_t smmu_fsynr0;
	uint64_t smmu_pt_pa;
	uint32_t smmu_cb_off;
	vm_offset_t smmu_glob_va;
	vm_offset_t smmu_cb_map;
	uint32_t wait_ms;
	uint32_t trace_ms;
	uint32_t max_intent;
	uint32_t mem_map_handle;
	uint32_t graph_ch;
	uint32_t hw_ch;
	uint32_t qaif_slots;
	uint32_t frame_bytes;
	uint32_t b11_words[9];
	vm_offset_t buf_va;
	vm_offset_t tbl_va;
	uint64_t dsp_addr;
	int16_t *sink_ring;
	/* 30,720 does not divide 2^32. A 32-bit cursor would jump to a
	 * different physical ring position after 24.86 hours at 48 kHz. */
	uint64_t sink_head;
	uint64_t sink_tail;
	uint32_t sink_dropped;
	int32_t sink_peak_logged;
	uint64_t sink_frames_in;
	uint64_t sink_frames_fed;
	uint64_t sink_periods;
	uint64_t sink_short_periods;
	uint64_t sink_padding;
	uint64_t sink_short_nonzero;
	uint64_t sink_short_mid;
	uint64_t sink_short_eos;
	uint64_t sink_last_pad_us;
	bool sink_last_pad_open;
	struct venice_pcm_cadence cadence;
	struct venice_wfm_stats wfm;
	struct venice_pcm_audit pcm_audit;
	uint32_t stereo_mode;
	uint32_t sink_unmute;
	uint32_t tone_mode;
	uint32_t limiter_en;
	uint64_t sink_lim_samples;
	/* Per-channel transitions around the limiter. No sample history in logs. */
	uint32_t pre_big, post_big, new_big, period_big, pre_peak_step, post_peak_step;
	struct venice_amp_idle amp_idle[VENICE_AMP_IDLE_MAX];
	uint32_t amp_idle_count;
	struct venice_amp_quiet quiet;
	uint32_t unmute_calls;
	uint32_t mi_wire;
} v_graph;

#include "venice_adsp_tx.h"

static int
venice_adsp_pm_is_active(void)
{
	if (venice_adsp_tx_is_active()) {
		return 1;
	}
	if (__atomic_load_n(&v_graph.feeder_runs, __ATOMIC_ACQUIRE)) {
		uint64_t head = __atomic_load_n(&v_graph.sink_head, __ATOMIC_ACQUIRE);
		uint64_t tail = __atomic_load_n(&v_graph.sink_tail, __ATOMIC_ACQUIRE);
		if (head != tail ||
		    __atomic_load_n(&v_pm_zc_staged, __ATOMIC_ACQUIRE) != 0u ||
		    __atomic_load_n(&v_pm_inflight, __ATOMIC_ACQUIRE) != 0u) {
			return 1;
		}
	}
	return 0;
}

static inline bool
venice_adsp_bt_route_active(void)
{
	if (hakios_audio_get_route == NULL) {
		return false;
	}
	uint32_t r = hakios_audio_get_route();
	return r == HAKIOS_AUDIO_ROUTE_BT_A2DP || r == HAKIOS_AUDIO_ROUTE_BT_HFP;
}

static int
venice_adsp_pm_enter_standby(void)
{
	venice_pm_lock_ensure();
	lck_mtx_lock(&pm_state_lock);
	if (!v_graph.sink_active || !venice_adsp_audible_is_open()) {
		lck_mtx_unlock(&pm_state_lock);
		return ENODEV;
	}
	if (__atomic_load_n(&v_pm_standby, __ATOMIC_ACQUIRE) != 0u) {
		lck_mtx_unlock(&pm_state_lock);
		return 0;
	}
	if (venice_adsp_pm_is_active()) {
		lck_mtx_unlock(&pm_state_lock);
		return EBUSY;
	}
	bool top_ok = true, bot_ok = true;
	if (venice_adsp_audible_side_unmuted(0u)) {
		top_ok = venice_adsp_audible_standby_one(0u);
	}
	if (venice_adsp_audible_side_unmuted(1u)) {
		bot_ok = venice_adsp_audible_standby_one(1u);
	}
	if (top_ok && bot_ok) {
		__atomic_store_n(&v_pm_standby, 1u, __ATOMIC_RELEASE);
		if (hakios_audio_pm_notify_standby != NULL) {
			hakios_audio_pm_notify_standby(1);
		}
	}
	uint32_t route = __atomic_load_n(&v_pm_active_route, __ATOMIC_ACQUIRE);
	lck_mtx_unlock(&pm_state_lock);
	tell("VENICE-ADSP-PM: enter_standby route=%u top=%u bot=%u ok=%u\n",
	    route, top_ok ? 1u : 0u, bot_ok ? 1u : 0u, (top_ok && bot_ok) ? 1u : 0u);
	return (top_ok && bot_ok) ? 0 : EIO;
}

static int
venice_adsp_pm_exit_standby(void)
{
	venice_pm_lock_ensure();
	lck_mtx_lock(&pm_state_lock);
	if (__atomic_load_n(&v_pm_standby, __ATOMIC_ACQUIRE) == 0u) {
		lck_mtx_unlock(&pm_state_lock);
		return 0;
	}
	if (!v_graph.sink_active || !venice_adsp_audible_is_open()) {
		lck_mtx_unlock(&pm_state_lock);
		return ENODEV;
	}
	uint32_t route = __atomic_load_n(&v_pm_active_route, __ATOMIC_ACQUIRE);
	bool top_ok = venice_adsp_audible_resume_one(0u);
	bool bot_ok = true;
	if (route == HAKIOS_AUDIO_ROUTE_SPEAKER) {
		bot_ok = venice_adsp_audible_resume_one(1u);
	}
	if (top_ok && bot_ok) {
		__atomic_store_n(&v_pm_standby, 0u, __ATOMIC_RELEASE);
		if (hakios_audio_pm_notify_standby != NULL) {
			hakios_audio_pm_notify_standby(0);
		}
	}
	lck_mtx_unlock(&pm_state_lock);
	tell("VENICE-ADSP-PM: exit_standby route=%u top=%u bot=%u ok=%u\n",
	    route, top_ok ? 1u : 0u, bot_ok ? 1u : 0u, (top_ok && bot_ok) ? 1u : 0u);
	return (top_ok && bot_ok) ? 0 : EIO;
}

static int
venice_adsp_set_route(uint32_t route)
{
	if (route != HAKIOS_AUDIO_ROUTE_SPEAKER && route != HAKIOS_AUDIO_ROUTE_EARPIECE) {
		return EINVAL;
	}
	venice_pm_lock_ensure();
	lck_mtx_lock(&pm_state_lock);
	uint32_t standby = __atomic_load_n(&v_pm_standby, __ATOMIC_ACQUIRE);
	bool top_ok = true, bot_ok = true;
	if (standby == 0u && v_graph.sink_active && venice_adsp_audible_is_open()) {
		if (route == HAKIOS_AUDIO_ROUTE_EARPIECE) {
			/* Keep top 0x40 running with full Halo/MPU/VPBR/NG protection; power down bottom 0x41. */
			if (venice_adsp_audible_side_unmuted(1u)) {
				bot_ok = venice_adsp_audible_standby_one(1u);
			}
			if (!venice_adsp_audible_side_unmuted(0u)) {
				top_ok = venice_adsp_audible_resume_one(0u);
			}
		} else {
			if (!venice_adsp_audible_side_unmuted(0u)) {
				top_ok = venice_adsp_audible_resume_one(0u);
			}
			if (!venice_adsp_audible_side_unmuted(1u)) {
				bot_ok = venice_adsp_audible_resume_one(1u);
			}
		}
	}
	if (top_ok && bot_ok) {
		__atomic_store_n(&v_pm_active_route, route, __ATOMIC_RELEASE);
	}
	lck_mtx_unlock(&pm_state_lock);
	tell("VENICE-ADSP-ROUTE-SW: route=%u top=%u bot=%u standby=%u ok=%u\n",
	    route, top_ok ? 1u : 0u, bot_ok ? 1u : 0u, standby, (top_ok && bot_ok) ? 1u : 0u);
	return (top_ok && bot_ok) ? 0 : EIO;
}

static const struct hakios_audio_backend_ops venice_adsp_pm_ops = {
	.version = HAKIOS_AUDIO_BACKEND_OPS_VERSION,
	.struct_size = HAKIOS_AUDIO_BACKEND_OPS_SIZE,
	.is_active = venice_adsp_pm_is_active,
	.enter_standby = venice_adsp_pm_enter_standby,
	.exit_standby = venice_adsp_pm_exit_standby,
	.set_route = venice_adsp_set_route,
};

const struct hakios_audio_backend_ops *
venice_adsp_get_pm_audio_ops(void)
{
	return &venice_adsp_pm_ops;
}

static uint32_t
venice_graph_mi_requested(void)
{
	uint32_t mode = 0u;
	PE_parse_boot_argn("adsp_mi", &mode, sizeof(mode));
	return mode <= 4u ? mode : 0u;
}

static uint32_t
venice_graph_rx_sg(void)
{
	return v_graph.mi_wire == 2u ? 0xb000016au : VENICE_AR_SG_QAIF_RX;
}

static uint32_t
venice_graph_mfc_iid(void)
{
	return v_graph.mi_wire == 2u ? 0x4675u : VENICE_AR_IID_MI_MFC;
}

static uint32_t
venice_graph_qaif_iid(void)
{
	if (v_graph.mi_wire == 2u) return 0x49f8u;
	return v_graph.mi_wire ? VENICE_AR_IID_MI_QAIF_RX : VENICE_AR_IID_QAIF_RX;
}

static void
venice_graph_put_u32(uint8_t *dst, uint32_t *off, uint32_t val)
{
	memcpy(dst + *off, &val, 4u);
	*off += 4u;
}

static void
venice_graph_put_prop32(uint8_t *dst, uint32_t *off, uint32_t pid, uint32_t val)
{
	venice_graph_put_u32(dst, off, pid);
	venice_graph_put_u32(dst, off, 4u);
	venice_graph_put_u32(dst, off, val);
}

static void
venice_graph_put_prop64(uint8_t *dst, uint32_t *off, uint32_t pid, uint32_t w0, uint32_t w1)
{
	venice_graph_put_u32(dst, off, pid);
	venice_graph_put_u32(dst, off, 8u);
	venice_graph_put_u32(dst, off, w0);
	venice_graph_put_u32(dst, off, w1);
}

static uint32_t
venice_graph_smmu_rd32(vm_offset_t base, uint32_t off)
{
	uint32_t val = rd(base + off);
	hakios_barrier();
	return val;
}

static void
venice_graph_smmu_wr32(vm_offset_t base, uint32_t off, uint32_t val)
{
	wr(base + off, val);
	hakios_barrier();
}

static bool
venice_graph_smmu_setup(const struct hakios_board *board, uint32_t smmu_mode)
{
	uint64_t smmu_phys = (board != NULL && board->smmu.apps != 0u) ? (uint64_t)board->smmu.apps : VENICE_APPS_SMMU_PHYS;
	uint64_t buf_pa = 0ULL;

	if (v_graph.buf_va == 0 &&
	    kmem_alloc(kernel_map, &v_graph.buf_va, VENICE_GRAPH_BUF_BYTES,
	        KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		v_graph.buf_va = 0;
		return false;
	}
	buf_pa = kvtophys(v_graph.buf_va);
	if (buf_pa == 0ULL) {
		return false;
	}
	FlushPoC_DcacheRegion(v_graph.buf_va, VENICE_GRAPH_BUF_BYTES);

	if (smmu_mode == 2u) {
		v_graph.smmu_skipped = true;
		v_graph.dsp_addr = buf_pa | VENICE_AUDIO_SMMU_SID_BITS;
		return true;
	}

	lck_mtx_lock(&hakios_smmu_lock);
	vm_offset_t glob_va = ml_io_map_unmappable((vm_offset_t)smmu_phys, 0x4000u, VM_WIMG_IO);
	if (glob_va == 0) {
		lck_mtx_unlock(&hakios_smmu_lock);
		v_graph.smmu_skipped = true;
		v_graph.dsp_addr = buf_pa | VENICE_AUDIO_SMMU_SID_BITS;
		return true;
	}

	uint32_t scr0 = venice_graph_smmu_rd32(glob_va, V_SMMU_SCR0);
	uint32_t idr0 = venice_graph_smmu_rd32(glob_va, V_SMMU_IDR0);
	uint32_t idr1 = venice_graph_smmu_rd32(glob_va, V_SMMU_IDR1);
	if ((scr0 & 1u) != 0u || (scr0 & (1u << 3)) != 0u) {
		/* Whole SMMU bypassed or 16-bit extended stream IDs unsupported here */
		ml_io_unmap(glob_va, 0x4000u);
		lck_mtx_unlock(&hakios_smmu_lock);
		v_graph.smmu_passed = ((scr0 & 1u) != 0u);
		v_graph.smmu_skipped = !v_graph.smmu_passed;
		v_graph.dsp_addr = buf_pa | VENICE_AUDIO_SMMU_SID_BITS;
		return true;
	}

	uint32_t page = ((idr1 >> 31) != 0u) ? 0x10000u : 0x1000u;
	uint32_t pages = 2u << ((idr1 >> 28) & 7u);
	uint32_t matches = idr0 & 0xffu;
	uint32_t contexts = idr1 & 0xffu;
	if (matches > VSMMU_MAX_SMRS) matches = VSMMU_MAX_SMRS;
	if (contexts > VSMMU_MAX_CBS) contexts = VSMMU_MAX_CBS;
	if (page != 0x1000u || 2u * pages * page != 0x100000u) {
		ml_io_unmap(glob_va, 0x4000u);
		lck_mtx_unlock(&hakios_smmu_lock);
		return false;
	}

	struct venice_smmu_inst_state *gst =
	    &g_venice_smmu_global_state.inst[VENICE_SMMU_INST_APPS];
	vsmmu_spin_lock(&gst->spinlock);
	venice_smmu_init_inst_locked(gst, VENICE_SMMU_INST_APPS);

	bool used[VSMMU_MAX_CBS];
	bzero(used, sizeof(used));
	for (uint32_t c = 0u; c < contexts; c++) {
		if (vsmmu_bmap_test(gst->cb_active_bmap, c)) {
			used[c] = true;
		}
	}
	uint32_t free_match = ~0u;
	for (uint32_t n = 0u; n < matches && V_SMMU_SMR(n) < 0xc00u; n++) {
		uint32_t smr = venice_graph_smmu_rd32(glob_va, V_SMMU_SMR(n));
		uint32_t s2cr = venice_graph_smmu_rd32(glob_va, V_SMMU_S2CR(n));
		if ((smr >> 31) != 0u) {
			uint32_t stream = smr & 0x7fffu;
			uint32_t mask = (smr >> 16) & 0x7fffu;
			uint32_t cb = s2cr & 0xffu;
			if (((s2cr >> 16) & 3u) == 0u && cb < VSMMU_MAX_CBS) {
				used[cb] = true;
			}
			/* Full symmetric ternary-CAM overlap check (0x0c01/0x0080 vs all 140 SMRs) */
			if (venice_smmu_ternary_overlap((uint16_t)VENICE_AUDIO_SMMU_STREAM,
			        (uint16_t)VENICE_AUDIO_SMMU_MASK,
			        (uint16_t)stream, (uint16_t)mask)) {
				if (((s2cr >> 16) & 3u) == 1u && smmu_mode == 0u) {
					vsmmu_spin_unlock(&gst->spinlock);
					v_graph.smmu_passed = true;
					v_graph.dsp_addr = buf_pa | VENICE_AUDIO_SMMU_SID_BITS;
					ml_io_unmap(glob_va, 0x4000u);
					lck_mtx_unlock(&hakios_smmu_lock);
					return true;
				}
				gst->multi_match_prevented_cnt++;
				vsmmu_spin_unlock(&gst->spinlock);
				ml_io_unmap(glob_va, 0x4000u);
				lck_mtx_unlock(&hakios_smmu_lock);
				return false;
			}
		}
	}
	/* Dedicated ADSP partition SMR[8..9], fallback dynamic pool SMR[48..135] */
	for (uint32_t pass = 0u; pass < 2u && free_match == ~0u; pass++) {
		uint32_t s_start = (pass == 0u) ? VSMMU_APPS_ADSP_SMR_BASE : VSMMU_APPS_DYN_SMR_BASE;
		uint32_t s_end = (pass == 0u) ?
		    (VSMMU_APPS_ADSP_SMR_BASE + VSMMU_APPS_ADSP_SMR_CNT) : VSMMU_APPS_DYN_SMR_LIMIT;
		if (s_end > matches) {
			s_end = matches;
		}
		for (uint32_t n = s_start; n < s_end && V_SMMU_SMR(n) < 0xc00u; n++) {
			if (vsmmu_bmap_test(gst->smr_active_bmap, n)) {
				continue;
			}
			uint32_t smr = venice_graph_smmu_rd32(glob_va, V_SMMU_SMR(n));
			if ((smr >> 31) == 0u) {
				free_match = n;
				v_graph.smmu_old_smr = 0u;
				v_graph.smmu_old_s2cr = 0u;
				break;
			}
		}
	}
	vsmmu_spin_unlock(&gst->spinlock);

	if (free_match == ~0u || contexts <= V_SMMU_MIN_FREE_CB) {
		ml_io_unmap(glob_va, 0x4000u);
		lck_mtx_unlock(&hakios_smmu_lock);
		return false;
	}

	uint32_t cr2_before = venice_graph_smmu_rd32(glob_va, V_SMMU_CR2);
	uint32_t cr2_after = cr2_before;
	if ((cr2_before & (1u << 26)) != 0u) {
		/* Linux qsmmuv500_cfg_probe: clear GR0_CR2 bit 26 before configuring CB */
		venice_graph_smmu_wr32(glob_va, V_SMMU_CR2, cr2_before & ~(1u << 26));
		cr2_after = venice_graph_smmu_rd32(glob_va, V_SMMU_CR2);
	}
	v_graph.smmu_cr2_before = cr2_before;
	v_graph.smmu_cr2_after = cr2_after;

	if (v_graph.tbl_va == 0 &&
	    kmem_alloc(kernel_map, &v_graph.tbl_va, VENICE_GRAPH_TBL_BYTES,
	        KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		v_graph.tbl_va = 0;
		ml_io_unmap(glob_va, 0x4000u);
		lck_mtx_unlock(&hakios_smmu_lock);
		return false;
	}

	uint64_t *root = (uint64_t *)v_graph.tbl_va;
	uint64_t *second = (uint64_t *)(v_graph.tbl_va + 4096u);
	uint64_t *third = (uint64_t *)(v_graph.tbl_va + 8192u);
	bzero((void *)v_graph.tbl_va, VENICE_GRAPH_TBL_BYTES);
	root[(VENICE_AUDIO_SMMU_IOVA >> 30) & 0x1ffu] = kvtophys((vm_offset_t)second) | 3ULL;
	second[(VENICE_AUDIO_SMMU_IOVA >> 21) & 0x1ffu] = kvtophys((vm_offset_t)third) | 3ULL;
	for (uint32_t pg = 0u; pg < VENICE_GRAPH_BUF_BYTES / 4096u; pg++) {
		uint64_t pg_pa = kvtophys(v_graph.buf_va + 4096ULL * pg);
		if (pg_pa == 0ULL) {
			ml_io_unmap(glob_va, 0x4000u);
			lck_mtx_unlock(&hakios_smmu_lock);
			return false;
		}
		third[((VENICE_AUDIO_SMMU_IOVA >> 12) & 0x1ffu) + pg] = pg_pa | V_SMMU_PTE_ATTR;
	}
	hakios_cache_flush(v_graph.tbl_va, v_graph.tbl_va + VENICE_GRAPH_TBL_BYTES);
	uint64_t tbl_pa = kvtophys(v_graph.tbl_va);
	uint32_t sees = (1u << 31) | ((uint32_t)VENICE_AUDIO_SMMU_MASK << 16) | VENICE_AUDIO_SMMU_STREAM;
	bool use_byp_cb = (smmu_mode == 3u);

	uint32_t cb_cands[VSMMU_MAX_CBS];
	uint32_t n_cb_cands = 0u;
	for (uint32_t c = VSMMU_APPS_ADSP_CB_BASE;
	     c < VSMMU_APPS_ADSP_CB_BASE + VSMMU_APPS_ADSP_CB_CNT && c < contexts; c++) {
		if (!used[c]) cb_cands[n_cb_cands++] = c;
	}
	for (uint32_t c = VSMMU_APPS_DYN_CB_BASE;
	     c < VSMMU_APPS_DYN_CB_LIMIT && c < contexts; c++) {
		if (!used[c]) cb_cands[n_cb_cands++] = c;
	}

	for (uint32_t ci = 0u; ci < n_cb_cands; ci++) {
		uint32_t cb = cb_cands[ci];
		uint64_t cb_phys = smmu_phys + (uint64_t)(pages + cb) * page;
		uint64_t cb_aligned = cb_phys & ~0x3fffULL;
		uint32_t cb_off = (uint32_t)(cb_phys - cb_aligned);
		vm_offset_t cb_map = ml_io_map_unmappable((vm_offset_t)cb_aligned, 0x4000u, VM_WIMG_IO);
		if (cb_map == 0) {
			continue;
		}
		vm_offset_t cb_va = cb_map + cb_off;
		uint32_t old_sctlr = venice_graph_smmu_rd32(cb_va, V_SMMU_CB_SCTLR);
		if ((old_sctlr & 1u) != 0u) {
			ml_io_unmap(cb_map, 0x4000u);
			continue;
		}
		old_sctlr = 0u; /* Never restore uninitialized power-on SRAM garbage */

		uint64_t table_root = tbl_pa | ((uint64_t)cb << 48);
		venice_graph_smmu_wr32(cb_va, V_SMMU_CB_SCTLR, 0u);
		venice_graph_smmu_wr32(glob_va, page + 0x800u + 4u * cb, 1u);
		venice_graph_smmu_wr32(glob_va, page + 4u * cb, V_SMMU_CBAR_S1);
		uint32_t rd_cba2r = venice_graph_smmu_rd32(glob_va, page + 0x800u + 4u * cb);
		uint32_t rd_cbar = venice_graph_smmu_rd32(glob_va, page + 4u * cb);
		if (use_byp_cb && (rd_cba2r & 1u) != 0u && (rd_cbar & 0x30000u) != 0x10000u) {
			venice_graph_smmu_wr32(glob_va, page + 4u * cb, V_SMMU_CBAR_BYPASS_S2);
			rd_cbar = venice_graph_smmu_rd32(glob_va, page + 4u * cb);
		}
		if ((rd_cba2r & 1u) == 0u || (rd_cbar & 0x30000u) != 0x10000u) {
			venice_graph_smmu_wr32(cb_va, V_SMMU_CB_SCTLR, old_sctlr);
			ml_io_unmap(cb_map, 0x4000u);
			continue;
		}

		venice_graph_smmu_wr32(cb_va, V_SMMU_CB_TCR2, V_SMMU_TCR2_36);
		venice_graph_smmu_wr32(cb_va, V_SMMU_CB_TCR, V_SMMU_TCR_39);
		venice_graph_smmu_wr32(cb_va, V_SMMU_CB_TTBR0, (uint32_t)table_root);
		venice_graph_smmu_wr32(cb_va, V_SMMU_CB_TTBR0 + 4u, (uint32_t)(table_root >> 32));
		venice_graph_smmu_wr32(cb_va, V_SMMU_CB_TTBR1, 0u);
		venice_graph_smmu_wr32(cb_va, V_SMMU_CB_TTBR1 + 4u, 0u);
		venice_graph_smmu_wr32(cb_va, V_SMMU_CB_MAIR0, V_SMMU_MAIR0_VAL);
		venice_graph_smmu_wr32(cb_va, V_SMMU_CB_MAIR1, 0u);
		venice_graph_smmu_wr32(cb_va, V_SMMU_CB_FSR, V_SMMU_FSR_ALL);
		venice_graph_smmu_wr32(cb_va, V_SMMU_CB_TLBIASID, cb);
		venice_graph_smmu_wr32(cb_va, V_SMMU_CB_TLBSYNC, 1u);
		for (uint32_t ms = 0u; ms < 50u && (venice_graph_smmu_rd32(cb_va, V_SMMU_CB_TLBSTATUS) & 1u) != 0u; ms++) {
			sleep_ms(1);
		}
		uint32_t want_sctlr = use_byp_cb ? V_SMMU_SCTLR_BYP : V_SMMU_SCTLR_ON;
		venice_graph_smmu_wr32(cb_va, V_SMMU_CB_SCTLR, want_sctlr);
		uint32_t rd_sctlr = venice_graph_smmu_rd32(cb_va, V_SMMU_CB_SCTLR);
		if (use_byp_cb ? (rd_sctlr != V_SMMU_SCTLR_BYP) : ((rd_sctlr & 1u) == 0u)) {
			venice_graph_smmu_wr32(cb_va, V_SMMU_CB_SCTLR, old_sctlr);
			ml_io_unmap(cb_map, 0x4000u);
			continue;
		}

		venice_graph_smmu_wr32(glob_va, V_SMMU_S2CR(free_match), cb);
		venice_graph_smmu_wr32(glob_va, V_SMMU_SMR(free_match), sees);
		uint32_t rd_smr = venice_graph_smmu_rd32(glob_va, V_SMMU_SMR(free_match));
		uint32_t rd_s2cr = venice_graph_smmu_rd32(glob_va, V_SMMU_S2CR(free_match));
		rd_sctlr = venice_graph_smmu_rd32(cb_va, V_SMMU_CB_SCTLR);
		bool verify_ok = (rd_smr == sees) && ((rd_s2cr & 0x300ffu) == cb) &&
		    (use_byp_cb ? (rd_sctlr == V_SMMU_SCTLR_BYP) : ((rd_sctlr & 1u) != 0u));
		if (!verify_ok) {
			venice_graph_smmu_wr32(glob_va, V_SMMU_SMR(free_match), v_graph.smmu_old_smr);
			venice_graph_smmu_wr32(glob_va, V_SMMU_S2CR(free_match), v_graph.smmu_old_s2cr);
			venice_graph_smmu_wr32(cb_va, V_SMMU_CB_SCTLR, old_sctlr);
			ml_io_unmap(cb_map, 0x4000u);
			continue;
		}

		vsmmu_spin_lock(&gst->spinlock);
		vsmmu_bmap_set(gst->smr_active_bmap, free_match);
		gst->smr_owner[free_match] = (uint8_t)VENICE_SMMU_CLIENT_ADSP_AUDIO;
		vsmmu_bmap_set(gst->cb_active_bmap, cb);
		gst->cb_owner[cb] = (uint8_t)VENICE_SMMU_CLIENT_ADSP_AUDIO;
		vsmmu_spin_unlock(&gst->spinlock);

		v_graph.smmu_match = free_match;
		v_graph.smmu_ctx = cb;
		v_graph.smmu_old_sctlr = old_sctlr;
		v_graph.smmu_cbar = rd_cbar;
		v_graph.smmu_cba2r = rd_cba2r;
		v_graph.smmu_sctlr = rd_sctlr;
		v_graph.smmu_smr = rd_smr;
		v_graph.smmu_s2cr = rd_s2cr;
		v_graph.smmu_pre_fsr = venice_graph_smmu_rd32(cb_va, V_SMMU_CB_FSR);
		v_graph.smmu_sgfsr = venice_graph_smmu_rd32(glob_va, V_SMMU_SGFSR);
		v_graph.smmu_pt_pa = tbl_pa;
		v_graph.smmu_passed = use_byp_cb;
		v_graph.smmu_on = true;
		v_graph.smmu_glob_va = glob_va;
		v_graph.smmu_cb_map = cb_map;
		v_graph.smmu_cb_off = cb_off;
		v_graph.dsp_addr = use_byp_cb ? (buf_pa | VENICE_AUDIO_SMMU_SID_BITS) :
		    (VENICE_AUDIO_SMMU_IOVA | VENICE_AUDIO_SMMU_SID_BITS);
		lck_mtx_unlock(&hakios_smmu_lock);
		tell("VENICE-ADSP-SMMU: cr2=0x%x->0x%x match=%u cb=%u cba2r=0x%x cbar=0x%x sctlr=0x%x smr=0x%x s2cr=0x%x fsr=0x%x pt=0x%llx\n",
		    v_graph.smmu_cr2_before, v_graph.smmu_cr2_after, v_graph.smmu_match, v_graph.smmu_ctx,
		    v_graph.smmu_cba2r, v_graph.smmu_cbar, v_graph.smmu_sctlr, v_graph.smmu_smr, v_graph.smmu_s2cr,
		    v_graph.smmu_pre_fsr, (unsigned long long)v_graph.smmu_pt_pa);
		return true;
	}

	ml_io_unmap(glob_va, 0x4000u);
	lck_mtx_unlock(&hakios_smmu_lock);
	return false;
}

static void
venice_graph_smmu_restore(const struct hakios_board *board __unused, bool quiesce)
{
	if (!v_graph.smmu_on) {
		return;
	}
	if (!quiesce) {
		lck_mtx_lock(&hakios_smmu_lock);
	}
	vm_offset_t glob_va = v_graph.smmu_glob_va;
	vm_offset_t cb_map = v_graph.smmu_cb_map;
	uint32_t cb_off = v_graph.smmu_cb_off;
	if (glob_va != 0) {
		v_graph.smmu_sgfsr = venice_graph_smmu_rd32(glob_va, V_SMMU_SGFSR);
		if (cb_map != 0) {
			v_graph.smmu_fsr = venice_graph_smmu_rd32(cb_map + cb_off, V_SMMU_CB_FSR);
			if ((v_graph.smmu_fsr & ~0x400u) != 0u) {
				v_graph.smmu_far_lo = venice_graph_smmu_rd32(cb_map + cb_off, V_SMMU_CB_FAR);
				v_graph.smmu_far_hi = venice_graph_smmu_rd32(cb_map + cb_off, V_SMMU_CB_FAR + 4u);
				v_graph.smmu_fsynr0 = venice_graph_smmu_rd32(cb_map + cb_off, V_SMMU_CB_FSYNR0);
			}
		}
		struct venice_smmu_inst_state *gst =
		    &g_venice_smmu_global_state.inst[VENICE_SMMU_INST_APPS];
		vsmmu_spin_lock(&gst->spinlock);
		venice_smmu_init_inst_locked(gst, VENICE_SMMU_INST_APPS);
		uint32_t cur_smr = venice_graph_smmu_rd32(glob_va, V_SMMU_SMR(v_graph.smmu_match));
		if ((cur_smr & VSMMU_SMR_VALID) == 0u || cur_smr == v_graph.smmu_smr) {
			venice_graph_smmu_wr32(glob_va, V_SMMU_SMR(v_graph.smmu_match), 0u);
			venice_graph_smmu_wr32(glob_va, V_SMMU_S2CR(v_graph.smmu_match), 0u);
			gst->smr_owner[v_graph.smmu_match] = (uint8_t)VENICE_SMMU_CLIENT_NONE;
			vsmmu_bmap_clear(gst->smr_active_bmap, v_graph.smmu_match);
			if (cb_map != 0) {
				venice_graph_smmu_wr32(cb_map + cb_off, V_SMMU_CB_SCTLR, 0u);
				venice_graph_smmu_wr32(cb_map + cb_off, V_SMMU_CB_TTBR0, 0u);
				venice_graph_smmu_wr32(cb_map + cb_off, V_SMMU_CB_TTBR0 + 4u, 0u);
				venice_graph_smmu_wr32(cb_map + cb_off, V_SMMU_CB_TLBIASID, v_graph.smmu_ctx);
				venice_graph_smmu_wr32(cb_map + cb_off, V_SMMU_CB_TLBSYNC, 1u);
			}
			if (v_graph.smmu_ctx < VSMMU_MAX_CBS) {
				gst->cb_owner[v_graph.smmu_ctx] = (uint8_t)VENICE_SMMU_CLIENT_NONE;
				vsmmu_bmap_clear(gst->cb_active_bmap, v_graph.smmu_ctx);
			}
		} else {
			gst->foreign_teardown_prevented_cnt++;
		}
		vsmmu_spin_unlock(&gst->spinlock);
		(void)venice_graph_smmu_rd32(glob_va, V_SMMU_SMR(v_graph.smmu_match));
		if (!quiesce) {
			if (cb_map != 0) {
				ml_io_unmap(cb_map, 0x4000u);
			}
			ml_io_unmap(glob_va, 0x4000u);
		}
	}
	v_graph.smmu_glob_va = 0;
	v_graph.smmu_cb_map = 0;
	v_graph.smmu_cb_off = 0;
	v_graph.smmu_on = false;
	if (!quiesce) {
		lck_mtx_unlock(&hakios_smmu_lock);
	}
}

static uint32_t
venice_graph_dump_intents(void)
{
	char sb[96];
	size_t soff = 0u;
	uint32_t cnt = 0u, max_sz = 0u, ch_ours = 0u, ch_theirs = 0u;
	bool ch_open = false;

	lck_mtx_lock(&glink_lock);
	struct glink_channel *ch = &glink.channel[CHANNEL_GPR];
	ch_open = ch->open;
	ch_ours = ch->ours;
	ch_theirs = ch->theirs;
	sb[0] = '\0';
	for (unsigned i = 0u; i < sizeof(ch->their_intents) / sizeof(ch->their_intents[0]); i++) {
		if (!ch->their_intents[i].there) {
			continue;
		}
		cnt++;
		if (ch->their_intents[i].size > max_sz) {
			max_sz = ch->their_intents[i].size;
		}
		if (soff + 16u < sizeof(sb)) {
			int w = snprintf(sb + soff, sizeof(sb) - soff, "%s%u%s",
			    cnt == 1u ? "" : ",", ch->their_intents[i].size,
			    ch->their_intents[i].in_use ? "*" : "");
			if (w > 0) soff += (size_t)w;
		}
	}
	lck_mtx_unlock(&glink_lock);
	if (cnt == 0u) {
		snprintf(sb, sizeof(sb), "-");
	}
	tell("VENICE-ADSP-GLINK-INTENTS: open=%u ch=%u/%u cnt=%u max=%u ack=%u(p1=%u,p2=%u) sizes=[%s]\n",
	    ch_open ? 1u : 0u, ch_ours, ch_theirs, cnt, max_sz,
	    __atomic_load_n(&venice_gpr_st.gpr_intent_ack_cnt, __ATOMIC_RELAXED),
	    __atomic_load_n(&venice_gpr_st.gpr_intent_ack_p1, __ATOMIC_RELAXED),
	    __atomic_load_n(&venice_gpr_st.gpr_intent_ack_p2, __ATOMIC_RELAXED), sb);
	return max_sz;
}

static bool
venice_graph_gpr_cmd_ex(const char *tag, uint32_t dst_port, uint32_t opcode,
    const void *payload, uint32_t payload_bytes, uint32_t oob, uint32_t wait_ms,
    uint32_t *op_out, uint32_t *st_out, uint32_t *w0_out, int *rc_out)
{
	uint8_t pkt[768];
	uint32_t pkt_len = 24u + payload_bytes;
	uint32_t w0 = VENICE_GPR_HDR_WORD0(pkt_len);
	uint32_t sp = VENICE_GPR_PORT_GRAPH_CLIENT;
	uint32_t tok = __atomic_add_fetch(&venice_gpr_st.graph_seq, 1u, __ATOMIC_RELAXED);
	uint32_t rop = 0u, rst = 0u, rhdl = 0u, elapsed = 0u;
	int send_rc = 0;

	if (op_out != NULL) *op_out = 0u;
	if (st_out != NULL) *st_out = 0u;
	if (w0_out != NULL) *w0_out = 0u;
	if (rc_out != NULL) *rc_out = 0;
	if (pkt_len > sizeof(pkt)) {
		if (rc_out != NULL) *rc_out = -EMSGSIZE;
		if (tag != NULL) {
			tell("VENICE-ADSP-GTRACE: step=%s op=0x%x seq=%u len=%u oob=%u rc=%d rsp=0x0 st=0x0 hdl=0x0 ms=0\n",
			    tag, opcode, tok, pkt_len, oob, -EMSGSIZE);
		}
		return false;
	}
	if (!__atomic_load_n(&glink.channel[CHANNEL_GPR].open, __ATOMIC_ACQUIRE) || glink.broken || glink.given_up) {
		if (rc_out != NULL) *rc_out = -ENOTCONN;
		if (tag != NULL) {
			tell("VENICE-ADSP-GTRACE: step=%s op=0x%x seq=%u len=%u oob=%u rc=%d rsp=0x0 st=0x0 hdl=0x0 ms=0\n",
			    tag, opcode, tok, pkt_len, oob, -ENOTCONN);
		}
		return false;
	}

	bzero(pkt, pkt_len);
	memcpy(pkt + 0u, &w0, 4u);
	pkt[4] = VENICE_GPR_DOMAIN_ADSP;
	pkt[5] = VENICE_GPR_DOMAIN_APPS;
	memcpy(pkt + 8u, &sp, 4u);
	memcpy(pkt + 12u, &dst_port, 4u);
	memcpy(pkt + 16u, &tok, 4u);
	memcpy(pkt + 20u, &opcode, 4u);
	if (payload_bytes > 0u && payload != NULL) {
		memcpy(pkt + 24u, payload, payload_bytes);
	}

	if (tag != NULL) {
		tell("VENICE-ADSP-GTRACE: step=%s tx op=0x%x seq=%u len=%u oob=%u\n", tag, opcode, tok, pkt_len, oob);
	}

	__atomic_store_n(&venice_gpr_st.graph_rsp, false, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.graph_rsp_op, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.graph_rsp_tok, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.graph_status, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.graph_handle, 0u, __ATOMIC_RELEASE);
	uint64_t t0 = now_us();
	send_rc = glink_send(&glink.channel[CHANNEL_GPR], pkt, pkt_len);
	if (send_rc != 0) {
		elapsed = (uint32_t)((now_us() - t0) / 1000u);
		if (rc_out != NULL) *rc_out = -send_rc;
		if (tag != NULL) {
			tell("VENICE-ADSP-GTRACE: step=%s op=0x%x seq=%u len=%u oob=%u rc=%d rsp=0x0 st=0x0 hdl=0x0 ms=%u\n",
			    tag, opcode, tok, pkt_len, oob, -send_rc, elapsed);
		}
		return false;
	}
	bool got = false;
	for (uint32_t ms = 0u; ms < wait_ms && !glink.broken && !glink.given_up; ms++) {
		if (__atomic_load_n(&venice_gpr_st.graph_rsp, __ATOMIC_ACQUIRE)) {
			rop = __atomic_load_n(&venice_gpr_st.graph_rsp_op, __ATOMIC_ACQUIRE);
			rst = __atomic_load_n(&venice_gpr_st.graph_status, __ATOMIC_ACQUIRE);
			rhdl = __atomic_load_n(&venice_gpr_st.graph_handle, __ATOMIC_ACQUIRE);
			got = true;
			break;
		}
		sleep_ms(1);
	}
	elapsed = (uint32_t)((now_us() - t0) / 1000u);
	if (op_out != NULL) *op_out = rop;
	if (st_out != NULL) *st_out = rst;
	if (w0_out != NULL) *w0_out = rhdl;
	if (!got) {
		if (rc_out != NULL) *rc_out = -ETIMEDOUT;
	}
	if (tag != NULL) {
		tell("VENICE-ADSP-GTRACE: step=%s op=0x%x seq=%u len=%u oob=%u rc=%d rsp=0x%x st=0x%x hdl=0x%x ms=%u\n",
		    tag, opcode, tok, pkt_len, oob, got ? 0 : -ETIMEDOUT, rop, rst, rhdl, elapsed);
	}
	return got;
}

static bool
venice_graph_send_apm_cmd(const char *tag, uint32_t opcode, const uint8_t *inband_buf, uint32_t inband_len,
    uint32_t oob_off, uint32_t oob_enable, uint32_t max_intent,
    uint32_t wait_ms, uint32_t *op_out, uint32_t *st_out, int *rc_out)
{
	if (inband_len < 16u) {
		return false;
	}
	bool need_oob = (oob_enable != 0u) || (max_intent != 0u && inband_len + 24u > max_intent);
	if (need_oob && v_graph.mem_mapped && v_graph.mem_map_handle != 0u &&
	    v_graph.buf_va != 0 && oob_off + (inband_len - 16u) <= VENICE_GRAPH_BUF_BYTES) {
		uint32_t inner = inband_len - 16u;
		uint64_t oob_dsp = v_graph.dsp_addr + oob_off;
		uint32_t lsw = (uint32_t)oob_dsp;
		uint32_t msw = (uint32_t)(oob_dsp >> 32);
		uint8_t hdr[16];

		memcpy((void *)(v_graph.buf_va + oob_off), inband_buf + 16u, inner);
		FlushPoC_DcacheRegion(v_graph.buf_va + oob_off, inner);
		memcpy(hdr + 0u, &lsw, 4u);
		memcpy(hdr + 4u, &msw, 4u);
		memcpy(hdr + 8u, &v_graph.mem_map_handle, 4u);
		memcpy(hdr + 12u, &inner, 4u);
		return venice_graph_gpr_cmd_ex(tag, VENICE_AR_MOD_APM, opcode, hdr, sizeof(hdr), 1u,
		    wait_ms, op_out, st_out, NULL, rc_out);
	}
	return venice_graph_gpr_cmd_ex(tag, VENICE_AR_MOD_APM, opcode, inband_buf, inband_len, 0u,
	    wait_ms, op_out, st_out, NULL, rc_out);
}

static uint32_t
venice_graph_build_open(uint8_t *buf, uint32_t cap)
{
	const uint32_t qaif_iid = venice_graph_qaif_iid();
	uint32_t off = 16u; /* apm_cmd_header_t: in-band (0,0,0, payload_size at [12]) */
	uint32_t sz_off = 0u, pay_sz = 0u;

	if (cap < 768u) {
		return 0u;
	}
	bzero(buf, cap);

	/* 1. PARAM_ID_SUB_GRAPH_CONFIG (2 subgraphs: 0xb0000001 playback -> QAIF RX) */
	venice_graph_put_u32(buf, &off, VENICE_AR_MOD_APM);
	venice_graph_put_u32(buf, &off, VENICE_AR_PID_SUBGRAPH_CFG);
	sz_off = off;
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, 2u); /* num_sub_graphs */
	/* SG 1: 0xb0000001 */
	venice_graph_put_u32(buf, &off, VENICE_AR_SG_PLAYBACK);
	venice_graph_put_u32(buf, &off, 5u);
	venice_graph_put_prop32(buf, &off, VENICE_AR_PID_SG_PERF_MODE, 1u);
	venice_graph_put_prop32(buf, &off, VENICE_AR_PID_SG_DIRECTION, 2u);     /* RX */
	venice_graph_put_prop32(buf, &off, VENICE_AR_PID_SG_SCENARIO_ID, 1u);   /* AUDIO_PLAYBACK */
	venice_graph_put_prop64(buf, &off, VENICE_AR_PID_SG_HEAP_ID, 0x100000u, 0x10u);
	venice_graph_put_prop32(buf, &off, VENICE_AR_PID_SG_VOTABLE, 0x10u);
	/* RX subgraph 0xb0000002 or Mi mono 0xb000016a */
	venice_graph_put_u32(buf, &off, venice_graph_rx_sg());
	venice_graph_put_u32(buf, &off, 5u);
	venice_graph_put_prop32(buf, &off, VENICE_AR_PID_SG_PERF_MODE, 2u);
	venice_graph_put_prop32(buf, &off, VENICE_AR_PID_SG_DIRECTION, 2u);     /* RX */
	venice_graph_put_prop32(buf, &off, VENICE_AR_PID_SG_SCENARIO_ID, 0xffffffffu);
	venice_graph_put_prop64(buf, &off, VENICE_AR_PID_SG_HEAP_ID, 0x100000u, 0x10u);
	venice_graph_put_prop32(buf, &off, VENICE_AR_PID_SG_VOTABLE, 0x10u);
	if ((off & 7u) != 0u) venice_graph_put_u32(buf, &off, 0u);
	pay_sz = off - (sz_off + 8u);
	memcpy(buf + sz_off, &pay_sz, 4u);

	/* 2. PARAM_ID_CONTAINER_CONFIG (2 containers: 0xe0000001, 0xe0000002) */
	venice_graph_put_u32(buf, &off, VENICE_AR_MOD_APM);
	venice_graph_put_u32(buf, &off, VENICE_AR_PID_CONTAINER_CFG);
	sz_off = off;
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, 2u); /* num_containers */
	/* Container 1: 0xe0000001 */
	venice_graph_put_u32(buf, &off, VENICE_AR_CONT_PLAYBACK);
	venice_graph_put_u32(buf, &off, 8u);
	venice_graph_put_prop64(buf, &off, VENICE_AR_PID_CONT_CAP_ID, 1u, 0x0b001001u);
	venice_graph_put_prop32(buf, &off, VENICE_AR_PID_CONT_GRAPH_POS, 1u);
	venice_graph_put_prop32(buf, &off, VENICE_AR_PID_CONT_STACK_SZ, 0x1000u);
	venice_graph_put_prop32(buf, &off, VENICE_AR_PID_CONT_PROC_DOM, 2u); /* ADSP */
	venice_graph_put_prop32(buf, &off, VENICE_AR_PID_CONT_POS, 0xffffffffu);
	venice_graph_put_prop32(buf, &off, VENICE_AR_PID_CONT_HEAP, 1u);
	venice_graph_put_prop32(buf, &off, VENICE_AR_PID_CONT_FRAME_INFO, 1u);
	venice_graph_put_prop64(buf, &off, VENICE_AR_PID_CONT_THREAD_INFO, 0u, 0u);
	/* Container 2: 0xe0000002 */
	venice_graph_put_u32(buf, &off, VENICE_AR_CONT_QAIF_RX);
	venice_graph_put_u32(buf, &off, 8u);
	venice_graph_put_prop64(buf, &off, VENICE_AR_PID_CONT_CAP_ID, 1u, 0x0b001001u);
	venice_graph_put_prop32(buf, &off, VENICE_AR_PID_CONT_GRAPH_POS, 4u);
	venice_graph_put_prop32(buf, &off, VENICE_AR_PID_CONT_STACK_SZ, 0x1800u);
	venice_graph_put_prop32(buf, &off, VENICE_AR_PID_CONT_PROC_DOM, 2u);
	venice_graph_put_prop32(buf, &off, VENICE_AR_PID_CONT_POS, 0xffffffffu);
	venice_graph_put_prop32(buf, &off, VENICE_AR_PID_CONT_HEAP, 1u);
	venice_graph_put_prop32(buf, &off, VENICE_AR_PID_CONT_FRAME_INFO, 1u);
	venice_graph_put_prop64(buf, &off, VENICE_AR_PID_CONT_THREAD_INFO, 0u, 0u);
	if ((off & 7u) != 0u) venice_graph_put_u32(buf, &off, 0u);
	pay_sz = off - (sz_off + 8u);
	memcpy(buf + sz_off, &pay_sz, 4u);

	/* 3. PARAM_ID_MODULE_LIST_CONFIG (3 or 4 modules across 2 containers) */
	venice_graph_put_u32(buf, &off, VENICE_AR_MOD_APM);
	venice_graph_put_u32(buf, &off, VENICE_AR_PID_MODULE_LIST_CFG);
	sz_off = off;
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, 2u); /* num_module_list */
	/* List 1: (0xb0000001, 0xe0000001): WR_SH_MEM_EP + PCM_CONVERTER */
	venice_graph_put_u32(buf, &off, VENICE_AR_SG_PLAYBACK);
	venice_graph_put_u32(buf, &off, VENICE_AR_CONT_PLAYBACK);
	venice_graph_put_u32(buf, &off, 2u);
	venice_graph_put_u32(buf, &off, VENICE_AR_MOD_WR_SHMEM_EP);
	venice_graph_put_u32(buf, &off, VENICE_AR_IID_WR_SHMEM_EP);
	venice_graph_put_u32(buf, &off, VENICE_AR_MOD_PCM_CONVERTER);
	venice_graph_put_u32(buf, &off, VENICE_AR_IID_PCM_CONV);
	/* List 2: (RX subgraph, 0xe0000002): [Mi MFC ->] QAIF_RX */
	venice_graph_put_u32(buf, &off, venice_graph_rx_sg());
	venice_graph_put_u32(buf, &off, VENICE_AR_CONT_QAIF_RX);
	venice_graph_put_u32(buf, &off, v_graph.mi_wire ? 2u : 1u);
	if (v_graph.mi_wire) {
		venice_graph_put_u32(buf, &off, VENICE_AR_MOD_MFC);
		venice_graph_put_u32(buf, &off, venice_graph_mfc_iid());
	}
	venice_graph_put_u32(buf, &off, VENICE_AR_MOD_QAIF_RX);
	venice_graph_put_u32(buf, &off, qaif_iid);
	if ((off & 7u) != 0u) venice_graph_put_u32(buf, &off, 0u);
	pay_sz = off - (sz_off + 8u);
	memcpy(buf + sz_off, &pay_sz, 4u);

	/* 4. PARAM_ID_MOD_PROP (port counts for WR, PCM, [MFC], QAIF) */
	venice_graph_put_u32(buf, &off, VENICE_AR_MOD_APM);
	venice_graph_put_u32(buf, &off, VENICE_AR_PID_MOD_PROP);
	sz_off = off;
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, v_graph.mi_wire ? 4u : 3u);
	venice_graph_put_u32(buf, &off, VENICE_AR_IID_WR_SHMEM_EP);
	venice_graph_put_u32(buf, &off, 1u);
	venice_graph_put_prop64(buf, &off, VENICE_AR_PID_MOD_PORT_INFO, 0u, 1u);
	venice_graph_put_u32(buf, &off, VENICE_AR_IID_PCM_CONV);
	venice_graph_put_u32(buf, &off, 1u);
	venice_graph_put_prop64(buf, &off, VENICE_AR_PID_MOD_PORT_INFO, 1u, 1u);
	if (v_graph.mi_wire) {
		venice_graph_put_u32(buf, &off, venice_graph_mfc_iid());
		venice_graph_put_u32(buf, &off, 1u);
		venice_graph_put_prop64(buf, &off, VENICE_AR_PID_MOD_PORT_INFO, 1u, 1u);
	}
	venice_graph_put_u32(buf, &off, qaif_iid);
	venice_graph_put_u32(buf, &off, 1u);
	venice_graph_put_prop64(buf, &off, VENICE_AR_PID_MOD_PORT_INFO, 1u, 0u);
	if ((off & 7u) != 0u) venice_graph_put_u32(buf, &off, 0u);
	pay_sz = off - (sz_off + 8u);
	memcpy(buf + sz_off, &pay_sz, 4u);

	/* 5. PARAM_ID_MOD_DATA_LINK (outputs on 1, inputs on 2) */
	venice_graph_put_u32(buf, &off, VENICE_AR_MOD_APM);
	venice_graph_put_u32(buf, &off, VENICE_AR_PID_MOD_DATA_LINK);
	sz_off = off;
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, v_graph.mi_wire ? 3u : 2u); /* num_links */
	venice_graph_put_u32(buf, &off, VENICE_AR_IID_WR_SHMEM_EP);
	venice_graph_put_u32(buf, &off, 1u);
	venice_graph_put_u32(buf, &off, VENICE_AR_IID_PCM_CONV);
	venice_graph_put_u32(buf, &off, 2u);
	venice_graph_put_u32(buf, &off, VENICE_AR_IID_PCM_CONV);
	venice_graph_put_u32(buf, &off, 1u);
	if (v_graph.mi_wire) {
		venice_graph_put_u32(buf, &off, venice_graph_mfc_iid());
		venice_graph_put_u32(buf, &off, 2u);
		venice_graph_put_u32(buf, &off, venice_graph_mfc_iid());
		venice_graph_put_u32(buf, &off, 1u);
	}
	venice_graph_put_u32(buf, &off, qaif_iid);
	venice_graph_put_u32(buf, &off, 2u);
	if ((off & 7u) != 0u) venice_graph_put_u32(buf, &off, 0u);
	pay_sz = off - (sz_off + 8u);
	memcpy(buf + sz_off, &pay_sz, 4u);

	uint32_t total_pay = off - 16u;
	memcpy(buf + 12u, &total_pay, 4u);
	return off;
}

static uint32_t
venice_graph_build_set_cfg(uint8_t *buf, uint32_t cap, uint32_t qaif_slots, uint32_t hw_ch, uint32_t b11_ch2,
    uint32_t b11_w4)
{
	uint32_t off = 16u;
	uint32_t pay_sz = 0u;
	uint32_t slots = (qaif_slots == 2u || qaif_slots == 4u) ? qaif_slots : 4u;
	const uint32_t qaif_iid = venice_graph_qaif_iid();
	uint32_t ch = (hw_ch == 2u) ? 2u : 1u;
	uint32_t itlv = 0u, qmi = 0u, hwbw = 16u;
	PE_parse_boot_argn("adsp_itlv", &itlv, sizeof(itlv));
	if (itlv > 3u) itlv = 0u;
	PE_parse_boot_argn("adsp_qmi", &qmi, sizeof(qmi));
	PE_parse_boot_argn("adsp_hwbw", &hwbw, sizeof(hwbw));
	if (v_graph.mi_wire) {
		itlv = 3u;
		qmi = 1u;
		hwbw = 32u;
	}
	if (hwbw != 16u && hwbw != 32u) hwbw = 16u;
	uint32_t bw_ch = (ch << 16) | hwbw;
	/*
	 * PARAM_ID_AUDIO_IF_INTF_CFG (0x08001b11, 36B = 9 x u32; matches upstream
	 * sound/soc/qcom/qdsp6/audioreach.h struct param_id_audio_if_intf_cfg):
	 *   w0: {u16 qaif_type=0, u16 intf_idx=1}
	 *   w1: {u16 intf_mode=0, u16 ctrl_data_out_enable=1}
	 *   w2: u32 active_slot_mask (0x1 = slot 0 mono; 0x3 = slots 0+1 stereo)
	 *   w3: {u16 nslots_per_frame, u16 slot_width=32}
	 *   w4: u32 active_lane_mask (default 2; r1013 w4=2 OK, r1015 w4=1 OK, r1016 w4=3 FAIL)
	 *   w5: u32 frame_sync_rate (0, or 48000 for Mi_acdb_cal.acdb 0x4a23 via adsp_qmi=1)
	 *   w6: {u16 frame_sync_src=1, u16 frame_sync_mode=0 (or 2 via adsp_qmi=1)}
	 *   w7: {u16 invert_frame_sync_pulse=0, u16 frame_sync_data_delay=1}
	 *   w8: {u16 bit_clk_type=0, u16 inv_int_bit_clk=0}
	 *
	 * Fix (adsp-v42): v26..v41 b11_ch2=1 set w0=w1=0x30000 and w2=w6=2,
	 * corrupting intf_idx/ctrl_data_out_enable/frame_sync_src while leaving
	 * only 1 bit set in active_slot_mask (r1079 wr seq=8 rc=-60).
	 */
	uint32_t b11_w0 = 0x00010000u;
	uint32_t b11_w1 = 0x00010000u;
	uint32_t b11_w2 = (b11_ch2 != 0u) ? 0x00000003u : 0x00000001u;
	uint32_t b11_w3 = 0x00200000u | slots;
	uint32_t b11_w5 = 0x00000000u;
	uint32_t b11_w6 = 0x00000001u;
	uint32_t b11_ovr = 0u;

	if (qmi != 0u) {
		b11_w3 = 0x00200002u;
		b11_w5 = 0x0000bb80u;
		b11_w6 = 0x00020001u;
	}
	if (PE_parse_boot_argn("adsp_b11_w0", &b11_ovr, sizeof(b11_ovr)) && b11_ovr != 0u) {
		b11_w0 = b11_ovr;
		b11_w1 = b11_ovr; /* legacy v37 combined override unless adsp_b11_w1 is set */
	}
	if (PE_parse_boot_argn("adsp_b11_w1", &b11_ovr, sizeof(b11_ovr))) {
		b11_w1 = b11_ovr;
	}
	if (PE_parse_boot_argn("adsp_b11_w2", &b11_ovr, sizeof(b11_ovr))) {
		b11_w2 = b11_ovr;
	}
	if (PE_parse_boot_argn("adsp_b11_w6", &b11_ovr, sizeof(b11_ovr))) {
		b11_w6 = b11_ovr;
	}
	if (v_graph.mi_wire) {
		/* Do not mix legacy per-word overrides with the matched Mi profile. */
		b11_w0 = b11_w1 = 0x00010000u;
		b11_w2 = v_graph.mi_wire == 2u ? 1u : 3u; /* Mi MTLU k=1 speaker-mono or k=2 speaker */
		b11_w6 = 0x00020001u;
	}
	v_graph.b11_words[0] = b11_w0;
	v_graph.b11_words[1] = b11_w1;
	v_graph.b11_words[2] = b11_w2;
	v_graph.b11_words[3] = b11_w3;
	v_graph.b11_words[4] = b11_w4;
	v_graph.b11_words[5] = b11_w5;
	v_graph.b11_words[6] = b11_w6;
	v_graph.b11_words[7] = 0x00010000u;
	v_graph.b11_words[8] = 0x00000000u;

	if (cap < VENICE_GRAPH_CFG_CAP) {
		return 0u;
	}
	bzero(buf, cap);
	/* 1. PCM_CONVERTER cfg (0x4004 : 0x0800101f, 4B=[0] per art_mtp CDDO=0x0) */
	venice_graph_put_u32(buf, &off, VENICE_AR_IID_PCM_CONV);
	venice_graph_put_u32(buf, &off, VENICE_AR_PID_PCM_CONV_CFG);
	venice_graph_put_u32(buf, &off, 4u);
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, 0u); /* align 8 */

	/* 1b. Optional PCM_CONVERTER output format cfg (0x4004 : 0x08001008, 30B/29B -> 48B TLV).
	 * Matches Mi_acdb_cal.acdb 0xb000005a:0x40ec (ch=2, itlv=3) and 0xb00000b7:0x448f (ch=1, itlv=3). */
	if (itlv != 0u) {
		static const uint8_t fmt_hdr_base[22] = {
			0x01u, 0x00u, 0x00u, 0x00u, /* data_format = 1 (FIXED_POINT) */
			0x00u, 0x10u, 0x00u, 0x09u, /* fmt_id = 0x09001000 (MEDIA_FMT_ID_PCM) */
			0x12u, 0x00u, 0x00u, 0x00u, /* payload_size = 18 (ch=2; 17 for ch=1) */
			0x10u, 0x00u,               /* bit_width = 16 */
			0x01u, 0x00u,               /* alignment = 1 (LSB_ALIGNED) */
			0x10u, 0x00u,               /* bits_per_sample = 16 */
			0x0fu, 0x00u,               /* q_factor = 15 */
			0x01u, 0x00u                /* endianness = 1 (LITTLE_ENDIAN) */
		};
		uint32_t fmt_sz = (ch == 2u) ? 30u : 29u;
		uint8_t fmt_body[32];
		bzero(fmt_body, sizeof(fmt_body));
		memcpy(fmt_body, fmt_hdr_base, sizeof(fmt_hdr_base));
		fmt_body[22] = (uint8_t)itlv;
		fmt_body[23] = 0x00u;
		fmt_body[24] = 0x00u;
		fmt_body[25] = 0x00u;
		if (ch == 2u) {
			fmt_body[26] = 0x02u;
			fmt_body[27] = 0x00u;
			fmt_body[28] = 0x01u;
			fmt_body[29] = 0x02u;
		} else {
			fmt_body[8]  = 0x11u;
			fmt_body[26] = 0x01u;
			fmt_body[27] = 0x00u;
			fmt_body[28] = 0x03u;
		}
		venice_graph_put_u32(buf, &off, VENICE_AR_IID_PCM_CONV);
		venice_graph_put_u32(buf, &off, VENICE_AR_PID_PCM_OUT_FMT);
		venice_graph_put_u32(buf, &off, fmt_sz);
		venice_graph_put_u32(buf, &off, 0u);
		memcpy(buf + off, fmt_body, sizeof(fmt_body));
		off += (uint32_t)sizeof(fmt_body);
	}

	if (v_graph.mi_wire) {
		/* Mi_acdb_cal.acdb SG 0xb0000002 or 0xb000016a. Keep native channels, convert
		 * the *actual samples* at the DSP endpoint, never relabel S16 as S32. */
		const uint32_t mfc_iid = venice_graph_mfc_iid();
		const uint32_t mfc_cfg[] = {
			mfc_iid, VENICE_AR_PID_PCM_CONV_CFG, 4u, 0u, 0u, 0u,
			mfc_iid, VENICE_AR_PID_MFC_OUT_FMT, 8u, 0u, 48000u, 0xffff0020u,
			mfc_iid, VENICE_AR_PID_MFC_104D, 12u, 0u, 0u, 0u, 0u, 0u
		};
		_Static_assert(16u + 288u + sizeof(mfc_cfg) == VENICE_GRAPH_CFG_CAP, "MFC CFG capacity");
		memcpy(buf + off, mfc_cfg, sizeof(mfc_cfg));
		off += (uint32_t)sizeof(mfc_cfg);
	}
	/* 2. QAIF_RX HW_INTF_CFG (0x08001017, 12B=[48000, (ch<<16)|width, 1]) */
	venice_graph_put_u32(buf, &off, qaif_iid);
	venice_graph_put_u32(buf, &off, VENICE_AR_PID_HW_INTF_CFG);
	venice_graph_put_u32(buf, &off, 12u);
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, 48000u);
	venice_graph_put_u32(buf, &off, bw_ch);
	venice_graph_put_u32(buf, &off, 0x00000001u); /* DATA_FORMAT_FIXED_POINT */
	venice_graph_put_u32(buf, &off, 0u); /* align 8 */

	/* 3. QAIF_RX MTDO[0] cfg (0x43b1 : 0x08001b11, 36B from art_mtp MTDO=0x61bfc) */
	venice_graph_put_u32(buf, &off, qaif_iid);
	venice_graph_put_u32(buf, &off, VENICE_AR_PID_QAIF_CFG_1);
	venice_graph_put_u32(buf, &off, 36u);
	venice_graph_put_u32(buf, &off, 0u);
	for (uint32_t bi = 0u; bi < 9u; bi++) {
		venice_graph_put_u32(buf, &off, v_graph.b11_words[bi]);
	}
	venice_graph_put_u32(buf, &off, 0u); /* align 8 */

	/* 4. QAIF_RX cfg 0 (0x43b1 : 0x08001b12, 4B=[0]) */
	venice_graph_put_u32(buf, &off, qaif_iid);
	venice_graph_put_u32(buf, &off, VENICE_AR_PID_QAIF_CFG_0);
	venice_graph_put_u32(buf, &off, 4u);
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, 0u); /* align 8 */

	/* 5. QAIF_RX cfg 2 (0x43b1 : 0x08001b13, 8B=[2, 0]) */
	venice_graph_put_u32(buf, &off, qaif_iid);
	venice_graph_put_u32(buf, &off, VENICE_AR_PID_QAIF_CFG_2);
	venice_graph_put_u32(buf, &off, 8u);
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, 2u);
	venice_graph_put_u32(buf, &off, 0u);

	/* 6. QAIF_RX cfg 3 (0x43b1 : 0x08001b2f, 16B=[0x3e8, 0, 1, 0x186a0]) */
	venice_graph_put_u32(buf, &off, qaif_iid);
	venice_graph_put_u32(buf, &off, VENICE_AR_PID_QAIF_CFG_3);
	venice_graph_put_u32(buf, &off, 16u);
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, 0x000003e8u);
	venice_graph_put_u32(buf, &off, 0x00000000u);
	venice_graph_put_u32(buf, &off, 0x00000001u);
	venice_graph_put_u32(buf, &off, 0x000186a0u);

	/* 7-8. QAIF_RX optional zero flags (0x08001176, 0x080013d5, 4B=[0] each) */
	venice_graph_put_u32(buf, &off, qaif_iid);
	venice_graph_put_u32(buf, &off, VENICE_AR_PID_QAIF_INTF_EN_0);
	venice_graph_put_u32(buf, &off, 4u);
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, 0u); /* align 8 */

	venice_graph_put_u32(buf, &off, qaif_iid);
	venice_graph_put_u32(buf, &off, VENICE_AR_PID_QAIF_INTF_EN_1);
	venice_graph_put_u32(buf, &off, 4u);
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, 0u); /* align 8 */

	pay_sz = off - 16u;
	memcpy(buf + 12u, &pay_sz, 4u);
	return off;
}

static void
venice_graph_dump_hex_lines(const char *tag, const uint8_t *inner, uint32_t inner_len, uint32_t max_bytes)
{
	static const char hx[] = "0123456789abcdef";
	uint32_t n = inner_len < max_bytes ? inner_len : max_bytes;
	char line[73];

	for (uint32_t base = 0u; base < n; base += 32u) {
		uint32_t chunk = n - base;
		if (chunk > 32u) chunk = 32u;
		for (uint32_t i = 0u; i < chunk; i++) {
			uint8_t b = inner[base + i];
			line[i * 2u] = hx[b >> 4];
			line[i * 2u + 1u] = hx[b & 0xfu];
		}
		line[chunk * 2u] = '\0';
		tell("%s: off=%u tot=%u hex=%s\n", tag, base, inner_len, line);
	}
}

static void
venice_graph_dump_cfg_full(const uint8_t *inner, uint32_t inner_len, uint32_t qaif_slots, uint32_t hw_ch,
    uint32_t graph_ch, uint32_t frame_bytes)
{
	venice_graph_dump_hex_lines("VENICE-ADSP-CFGHEX", inner, inner_len, inner_len);
	uint32_t hw17[3] = { 0u, 0u, 0u };
	uint32_t b11[9] = { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u };
	uint32_t b12 = 0u, b13[2] = { 0u, 0u }, b2f[4] = { 0u, 0u, 0u, 0u }, itlv = 0u;
	uint32_t pos = 0u;
	while (pos + 16u <= inner_len) {
		uint32_t iid = 0u, pid = 0u, psz = 0u;
		memcpy(&iid, inner + pos + 0u, 4u);
		memcpy(&pid, inner + pos + 4u, 4u);
		memcpy(&psz, inner + pos + 8u, 4u);
		uint32_t tlv_len = 16u + ((psz + 7u) & ~7u);
		if (pos + tlv_len > inner_len) break;
		const uint8_t *p = inner + pos + 16u;
		if (iid == VENICE_AR_IID_PCM_CONV && pid == VENICE_AR_PID_PCM_OUT_FMT && psz >= 24u) {
			itlv = (uint32_t)p[22] | ((uint32_t)p[23] << 8);
		} else if (iid == venice_graph_qaif_iid()) {
			if (pid == VENICE_AR_PID_HW_INTF_CFG && psz >= 12u) {
				memcpy(hw17, p, 12u);
			} else if (pid == VENICE_AR_PID_QAIF_CFG_1 && psz >= 36u) {
				memcpy(b11, p, 36u);
			} else if (pid == VENICE_AR_PID_QAIF_CFG_0 && psz >= 4u) {
				memcpy(&b12, p, 4u);
			} else if (pid == VENICE_AR_PID_QAIF_CFG_2 && psz >= 8u) {
				memcpy(b13, p, 8u);
			} else if (pid == VENICE_AR_PID_QAIF_CFG_3 && psz >= 16u) {
				memcpy(b2f, p, 16u);
			}
		}
		pos += tlv_len;
	}
	tell("VENICE-ADSP-QAIF: slots=%u hw_ch=%u g_ch=%u fbytes=%u clk=(0x%x,%u) hw17=[%u,0x%x,%u] b11=[0x%x,0x%x,0x%x,0x%x,0x%x] itlv=%u\n",
	    qaif_slots, hw_ch, graph_ch, frame_bytes,
	    __atomic_load_n(&venice_gpr_st.prm_clk_id_held, __ATOMIC_ACQUIRE),
	    __atomic_load_n(&venice_gpr_st.prm_clk_hz_held, __ATOMIC_ACQUIRE),
	    hw17[0], hw17[1], hw17[2], b11[0], b11[1], b11[2], b11[3], b11[4], itlv);
	tell("VENICE-ADSP-QAIF2: b11_tail=[0x%x,0x%x,0x%x,0x%x] b12=0x%x b13=[%u,%u] b2f=[0x%x,%u,%u,0x%x]\n",
	    b11[5], b11[6], b11[7], b11[8], b12, b13[0], b13[1], b2f[0], b2f[1], b2f[2], b2f[3]);
}

static void
venice_graph_log_evt(const char *ctx)
{
	uint32_t cnt = __atomic_load_n(&venice_gpr_st.graph_evt_cnt, __ATOMIC_ACQUIRE);
	tell("VENICE-ADSP-GEVT: ctx=%s cnt=%u op=0x%x tok=%u len=%u w=[0x%x,0x%x,0x%x,0x%x]\n",
	    ctx, cnt, venice_gpr_st.graph_evt_op, venice_gpr_st.graph_evt_tok, venice_gpr_st.graph_evt_len,
	    venice_gpr_st.graph_evt_w[0], venice_gpr_st.graph_evt_w[1],
	    venice_gpr_st.graph_evt_w[2], venice_gpr_st.graph_evt_w[3]);
}

static inline void
venice_gpr_wdone_note_idle(void)
{
	__atomic_store_n(&venice_gpr_st.data_wr_last_us, 0ULL, __ATOMIC_RELEASE);
}

static void
venice_graph_reset_wdone_stats(void)
{
	__atomic_store_n(&venice_gpr_st.data_wr_err, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.data_wr_tx_cnt,
	    __atomic_load_n(&venice_gpr_st.data_wr_done, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.data_wr_raw_last_us, 0ULL, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.data_wr_last_us, 0ULL, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.data_wr_dt_cnt, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.data_wr_active_dt_cnt, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.data_wr_hw_frames, 0ULL, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.data_wr_sink_live, false, __ATOMIC_RELEASE);
	venice_gpr_st.data_wr_dt_min_us = 0u;
	venice_gpr_st.data_wr_dt_max_us = 0u;
	venice_gpr_st.data_wr_active_max_us = 0u;
	venice_gpr_st.data_wr_dt_sum_us = 0ULL;
	bzero(venice_gpr_st.data_wr_first_dt_us, sizeof(venice_gpr_st.data_wr_first_dt_us));
}

static void
venice_wfm_reset(uint64_t now)
{
	venice_wfm_stats_reset(&v_graph.wfm, now);
}

static inline void
venice_wfm_add_zero_run(uint32_t n)
{
	venice_wfm_stats_add_zero_run(&v_graph.wfm, n);
}

static void
venice_wfm_record(const int16_t *dst, uint32_t take_n, uint32_t ch, uint32_t period_frames, bool is_eos_pad)
{
	venice_wfm_stats_record(&v_graph.wfm, dst, take_n, ch, period_frames, is_eos_pad);
}

static void
venice_pcm_audit_emit(void)
{
	const struct venice_pcm_audit *a = &v_graph.pcm_audit;
	hakios_tl("VENICE-ADSP-PCM-AUDIT: max_step=%u/%u big=%u zdrop=%u clip=%u urun=%u ev=(%u,%u) u0=(%u,%u,%u)\n",
	    a->max_step_l, a->max_step_r, a->big_steps, a->zero_drops,
	    a->clip_cnt, a->active_underruns, a->first_ev_frame, a->first_ev_type,
	    a->first_urun_f, a->first_urun_zc, a->first_urun_nz);
}

static void
venice_wfm_emit_tl(const char *tag)
{
	uint32_t wcnt = __atomic_load_n(&venice_gpr_st.data_wr_dt_cnt, __ATOMIC_ACQUIRE);
	uint32_t wavg = wcnt > 0u ? (uint32_t)(venice_gpr_st.data_wr_dt_sum_us / (uint64_t)wcnt) : 0u;
	uint32_t wmax = wcnt > 0u ? venice_gpr_st.data_wr_dt_max_us : 0u;
	uint32_t wacnt = __atomic_load_n(&venice_gpr_st.data_wr_active_dt_cnt, __ATOMIC_ACQUIRE);
	uint32_t wamax = wacnt > 0u ? venice_gpr_st.data_wr_active_max_us : 0u;
	uint64_t tot = v_graph.wfm.total_frames;
	uint32_t rms_l = tot > 0u ? venice_isqrt64(v_graph.wfm.energy_sum[0] / tot) : 0u;
	uint32_t rms_r = tot > 0u ? venice_isqrt64(v_graph.wfm.energy_sum[1] / tot) : 0u;
	uint32_t imin = (v_graph.wfm.inflight_min == 0xffffffffu) ? 0u : v_graph.wfm.inflight_min;
	uint32_t iamin = (v_graph.wfm.inflight_active_min == 0xffffffffu) ? 0u : v_graph.wfm.inflight_active_min;
	uint32_t p_mid = v_graph.sink_short_mid > 0xffffffffULL ? 0xffffffffu : (uint32_t)v_graph.sink_short_mid;
	uint32_t p_eos = v_graph.sink_short_eos > 0xffffffffULL ? 0xffffffffu : (uint32_t)v_graph.sink_short_eos;
	uint32_t p_snz = v_graph.sink_short_nonzero > 0xffffffffULL ? 0xffffffffu : (uint32_t)v_graph.sink_short_nonzero;
	/* Worst-case line <= 146 B (even at UINT64_MAX frames/nz, 65535 pk/rms, 16 inf). */
	hakios_tl("VENICE-ADSP-WFM: %s s%uc%uu%ut%u f=%llu nz=%llu/%llu p%u/%u r%u/%u i%u/%u active_min=%u\n",
	    tag, v_graph.stereo_mode != 0u ? 1u : 0u, v_graph.graph_ch,
	    v_graph.sink_unmute != 0u ? 1u : 0u, v_graph.tone_mode != 0u ? 1u : 0u,
	    (unsigned long long)tot,
	    (unsigned long long)v_graph.wfm.nz_frames[0],
	    (unsigned long long)v_graph.wfm.nz_frames[1],
	    v_graph.wfm.peak[0], v_graph.wfm.peak[1],
	    rms_l, rms_r,
	    imin, v_graph.wfm.inflight_max, iamin);
	/* Worst-case line <= 130 B (even at UINT32_MAX across all 9 fields). */
	hakios_tl("VENICE-ADSP-WFM2: %s zg=%u/%u wd=%u/%u/%u/%u p=%u/%u/%u\n",
	    tag, v_graph.wfm.max_zero_run, v_graph.wfm.zgap_cnt,
	    wcnt, wavg, wmax, wamax, p_mid, p_eos, p_snz);
	v_graph.wfm.tl_reports++;
}

static void
venice_graph_log_wdone_stat(uint32_t elapsed_ms)
{
	uint32_t cnt = __atomic_load_n(&venice_gpr_st.data_wr_dt_cnt, __ATOMIC_ACQUIRE);
	uint32_t acnt = __atomic_load_n(&venice_gpr_st.data_wr_active_dt_cnt, __ATOMIC_ACQUIRE);
	uint32_t min_us = cnt > 0u ? venice_gpr_st.data_wr_dt_min_us : 0u;
	uint32_t max_us = cnt > 0u ? venice_gpr_st.data_wr_dt_max_us : 0u;
	uint32_t act_max_us = acnt > 0u ? venice_gpr_st.data_wr_active_max_us : 0u;
	uint32_t avg_us = cnt > 0u ? (uint32_t)(venice_gpr_st.data_wr_dt_sum_us / (uint64_t)cnt) : 0u;
	char first_s[96];
	size_t foff = 0u;
	uint32_t show = cnt < 8u ? cnt : 8u;

	first_s[0] = '\0';
	for (uint32_t i = 0u; i < show; i++) {
		if (foff + 14u >= sizeof(first_s)) break;
		int w = snprintf(first_s + foff, sizeof(first_s) - foff, "%s%u",
		    i == 0u ? "" : ",", venice_gpr_st.data_wr_first_dt_us[i]);
		if (w > 0) foff += (size_t)w;
	}
	tell("VENICE-ADSP-WDONE-STAT: cnt=%u min_us=%u avg_us=%u max_us=%u act_max_us=%u elapsed_ms=%u first_us=[%s]\n",
	    cnt, min_us, avg_us, max_us, act_max_us, elapsed_ms, show > 0u ? first_s : "-");
}

static bool
venice_graph_send_cfg_split(const uint8_t *cfg_buf, uint32_t cfg_len, uint32_t oob_mode, uint32_t max_intent,
    uint32_t wait_ms)
{
	uint8_t one[96];
	uint32_t pos = 16u, idx = 0u;
	bool core_ok = true;

	while (pos + 16u <= cfg_len) {
		uint32_t iid = 0u, pid = 0u, psz = 0u;
		memcpy(&iid, cfg_buf + pos + 0u, 4u);
		memcpy(&pid, cfg_buf + pos + 4u, 4u);
		memcpy(&psz, cfg_buf + pos + 8u, 4u);
		uint32_t tlv_len = 16u + ((psz + 7u) & ~7u);
		if (pos + tlv_len > cfg_len || 16u + tlv_len > sizeof(one)) {
			break;
		}
		bzero(one, 16u + tlv_len);
		memcpy(one + 12u, &tlv_len, 4u);
		memcpy(one + 16u, cfg_buf + pos, tlv_len);
		uint32_t rop = 0u, rst = 0u;
		bool ok = venice_graph_send_apm_cmd("cfgp", VENICE_APM_CMD_SET_CFG, one, 16u + tlv_len,
		    VENICE_GRAPH_OOB_CFG_OFF, oob_mode, max_intent, wait_ms, &rop, &rst, NULL);
		tell("VENICE-ADSP-CFGP: i=%u iid=0x%x pid=0x%x sz=%u ok=%u st=0x%x\n",
		    idx, iid, pid, psz, ok ? 1u : 0u, rst);
		if ((v_graph.mi_wire || pid == VENICE_AR_PID_PCM_CONV_CFG || pid == VENICE_AR_PID_HW_INTF_CFG ||
		    pid == VENICE_AR_PID_QAIF_CFG_1) && (!ok || rst != 0u)) {
			core_ok = false;
		}
		pos += tlv_len;
		idx++;
	}
	return core_ok && pos == cfg_len;
}

static bool
venice_graph_sg_cmd(const char *tag, uint32_t opcode, uint32_t wait_ms, uint32_t *op_out, uint32_t *st_out)
{
	/* Match libar-gsl.so: 16B apm_cmd_header_t + 16B param hdr + 16B aligned sg list (12B + 4B pad) */
	uint8_t buf[48];
	uint32_t off = 16u;
	uint32_t pay_sz = 32u;

	bzero(buf, sizeof(buf));
	memcpy(buf + 12u, &pay_sz, 4u);
	venice_graph_put_u32(buf, &off, VENICE_AR_MOD_APM);
	venice_graph_put_u32(buf, &off, VENICE_AR_PID_SUBGRAPH_LIST);
	venice_graph_put_u32(buf, &off, 12u);
	venice_graph_put_u32(buf, &off, 0u);
	venice_graph_put_u32(buf, &off, 2u);
	venice_graph_put_u32(buf, &off, VENICE_AR_SG_PLAYBACK);
	venice_graph_put_u32(buf, &off, venice_graph_rx_sg());
	venice_graph_put_u32(buf, &off, 0u); /* 8-byte alignment pad */
	return venice_graph_send_apm_cmd(tag, opcode, buf, off, VENICE_GRAPH_OOB_SG_OFF, 0u,
	    v_graph.max_intent, wait_ms, op_out, st_out, NULL);
}

static bool
venice_graph_shmem_map(const char *tag, uint64_t dsp_addr, uint32_t mem_bytes, uint32_t wait_ms,
    uint32_t *op_out, uint32_t *st_out, uint32_t *handle_out)
{
	uint8_t buf[20];
	uint32_t off = 0u;

	bzero(buf, sizeof(buf));
	venice_graph_put_u32(buf, &off, VENICE_AR_MEM_POOL_SHMEM8_4K | (1u << 16));
	venice_graph_put_u32(buf, &off, 0u); /* property_flag: physical / contiguous */
	venice_graph_put_u32(buf, &off, (uint32_t)dsp_addr);
	venice_graph_put_u32(buf, &off, (uint32_t)(dsp_addr >> 32));
	venice_graph_put_u32(buf, &off, mem_bytes);
	return venice_graph_gpr_cmd_ex(tag, VENICE_AR_MOD_APM, VENICE_APM_CMD_SHARED_MEM_MAP_REGIONS,
	    buf, off, 0u, wait_ms, op_out, st_out, handle_out, NULL);
}

static bool
venice_graph_shmem_unmap(const char *tag, uint32_t mem_map_handle, uint32_t wait_ms, uint32_t *op_out, uint32_t *st_out)
{
	uint8_t buf[4];
	memcpy(buf, &mem_map_handle, 4u);
	return venice_graph_gpr_cmd_ex(tag, VENICE_AR_MOD_APM, VENICE_APM_CMD_SHARED_MEM_UNMAP_REGIONS,
	    buf, 4u, 0u, wait_ms, op_out, st_out, NULL, NULL);
}

static bool
venice_graph_send_mf_raw(const char *tag, const uint8_t *buf, uint32_t buf_len, uint32_t wait_ms,
    uint32_t *op_out, uint32_t *st_out)
{
	uint8_t pkt[24 + 36];
	uint32_t pkt_len = 24u + buf_len;
	if (buf_len == 0u || pkt_len > sizeof(pkt)) {
		return false;
	}
	uint32_t before = __atomic_load_n(&venice_gpr_st.data_mf_done, __ATOMIC_ACQUIRE);
	uint32_t w0 = VENICE_GPR_HDR_WORD0(pkt_len);
	uint32_t sp = VENICE_GPR_PORT_GRAPH_CLIENT;
	uint32_t dp = VENICE_AR_IID_WR_SHMEM_EP;
	uint32_t tok = __atomic_add_fetch(&venice_gpr_st.graph_seq, 1u, __ATOMIC_RELAXED);
	uint32_t op = VENICE_DATA_CMD_WR_SHMEM_EP_MEDIA_FMT;

	bzero(pkt, pkt_len);
	memcpy(pkt + 0u, &w0, 4u);
	pkt[4] = VENICE_GPR_DOMAIN_ADSP;
	pkt[5] = VENICE_GPR_DOMAIN_APPS;
	memcpy(pkt + 8u, &sp, 4u);
	memcpy(pkt + 12u, &dp, 4u);
	memcpy(pkt + 16u, &tok, 4u);
	memcpy(pkt + 20u, &op, 4u);
	memcpy(pkt + 24u, buf, buf_len);

	__atomic_store_n(&venice_gpr_st.graph_rsp, false, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.graph_rsp_op, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.graph_status, 0u, __ATOMIC_RELEASE);
	tell("VENICE-ADSP-GTRACE: step=%s tx op=0x%x seq=%u len=%u oob=0\n", tag, op, tok, pkt_len);
	uint64_t t0 = now_us();
	int send_rc = glink_send(&glink.channel[CHANNEL_GPR], pkt, pkt_len);
	if (send_rc != 0) {
		tell("VENICE-ADSP-GTRACE: step=%s op=0x%x seq=%u len=%u oob=0 rc=%d rsp=0x0 st=0x0 ms=%u\n",
		    tag, op, tok, pkt_len, -send_rc, (uint32_t)((now_us() - t0) / 1000u));
		return false;
	}
	for (uint32_t ms = 0u; ms < wait_ms && !glink.broken && !glink.given_up; ms++) {
		if (__atomic_load_n(&venice_gpr_st.data_mf_done, __ATOMIC_ACQUIRE) != before) {
			uint32_t st = __atomic_load_n(&venice_gpr_st.data_mf_err, __ATOMIC_ACQUIRE);
			if (op_out != NULL) *op_out = VENICE_DATA_CMD_RSP_WR_MEDIA_FMT_DONE;
			if (st_out != NULL) *st_out = st;
			tell("VENICE-ADSP-GTRACE: step=%s op=0x%x seq=%u len=%u oob=0 rc=0 rsp=0x%x st=0x%x ms=%u\n",
			    tag, op, tok, pkt_len, VENICE_DATA_CMD_RSP_WR_MEDIA_FMT_DONE, st,
			    (uint32_t)((now_us() - t0) / 1000u));
			return true;
		}
		if (__atomic_load_n(&venice_gpr_st.graph_rsp, __ATOMIC_ACQUIRE)) {
			uint32_t rop = __atomic_load_n(&venice_gpr_st.graph_rsp_op, __ATOMIC_ACQUIRE);
			uint32_t st = __atomic_load_n(&venice_gpr_st.graph_status, __ATOMIC_ACQUIRE);
			if (op_out != NULL) *op_out = rop;
			if (st_out != NULL) *st_out = st;
			tell("VENICE-ADSP-GTRACE: step=%s op=0x%x seq=%u len=%u oob=0 rc=0 rsp=0x%x st=0x%x ms=%u\n",
			    tag, op, tok, pkt_len, rop, st, (uint32_t)((now_us() - t0) / 1000u));
			return true;
		}
		sleep_ms(1);
	}
	tell("VENICE-ADSP-GTRACE: step=%s op=0x%x seq=%u len=%u oob=0 rc=%d rsp=0x0 st=0x0 ms=%u\n",
	    tag, op, tok, pkt_len, -ETIMEDOUT, (uint32_t)((now_us() - t0) / 1000u));
	return false;
}

static uint32_t
venice_graph_build_mf_pcm(uint8_t *buf, uint32_t cap, uint32_t graph_ch, uint32_t pay_sz, bool u32_tail, uint32_t total_len)
{
	uint32_t off = 0u;
	uint32_t ch = (graph_ch == 1u) ? 1u : 2u;
	if (cap < total_len || total_len < 29u) {
		return 0u;
	}
	bzero(buf, total_len);
	venice_graph_put_u32(buf, &off, VENICE_AR_DATA_FMT_FIXED_POINT);
	venice_graph_put_u32(buf, &off, VENICE_AR_MEDIA_FMT_ID_PCM); /* 0x09001000 */
	venice_graph_put_u32(buf, &off, pay_sz);
	venice_graph_put_u32(buf, &off, HAKIOS_AUDIO_RATE); /* 48000 Hz */
	venice_graph_put_u32(buf, &off, 16u | (1u << 16));  /* bit_width=16, alignment=1 (LSB) */
	venice_graph_put_u32(buf, &off, 16u | (15u << 16)); /* bits_per_sample=16, q_factor=15 */
	if (u32_tail) {
		venice_graph_put_u32(buf, &off, 1u);
		venice_graph_put_u32(buf, &off, ch);
	} else {
		venice_graph_put_u32(buf, &off, 1u | (ch << 16));
	}
	/* The mono converter expects PCM_CHANNEL_C (3) at both ends.
	 * Keep the legacy non-Mi single-channel endpoint mapping unchanged. */
	buf[off++] = v_graph.mi_wire == 2u ? 3u : 1u;
	if (ch == 2u) {
		buf[off++] = 2u; /* PCM_CHANNEL_R */
	}
	return total_len;
}

static bool
venice_graph_send_media_fmt(uint32_t graph_ch, uint32_t wait_ms, uint32_t *op_out, uint32_t *st_out)
{
	static const struct {
		const char *tag;
		uint32_t pay_sz;
		bool u32_tail;
		uint32_t total_len;
	} variants_2ch[4] = {
		{ "mf",  18u, false, 32u }, /* spf standard payload_size=18 + 2B GPR 4B align -> len=56 */
		{ "mf1", 18u, false, 30u }, /* exact unpadded 12 + 18 -> len=54 */
		{ "mf2", 20u, false, 32u }, /* payload_size=20 with 2B pad inside pay_sz -> len=56 */
		{ "mf3", 24u, true,  36u }, /* u32 endianness + u32 num_channels -> len=60 */
	};
	static const struct {
		const char *tag;
		uint32_t pay_sz;
		bool u32_tail;
		uint32_t total_len;
	} variants_1ch[4] = {
		{ "mf",  17u, false, 32u }, /* 16B fixed + 1B ch_map[1] -> pay_sz=17, 4B aligned len=56 */
		{ "mf1", 17u, false, 29u }, /* exact unpadded 12 + 17 -> len=53 */
		{ "mf2", 20u, false, 32u }, /* 16 + 1 + 3 pad included in pay_sz -> len=56 */
		{ "mf3", 24u, true,  36u }, /* u32 endianness + u32 num_channels=1 -> len=60 */
	};
	uint8_t buf[36];
	uint32_t rop = 0u, rst = 0u;
	bool ok = false;

	for (uint32_t v = 0u; v < 4u; v++) {
		uint32_t pay_sz = (graph_ch == 1u) ? variants_1ch[v].pay_sz : variants_2ch[v].pay_sz;
		bool u32_tail = (graph_ch == 1u) ? variants_1ch[v].u32_tail : variants_2ch[v].u32_tail;
		uint32_t tlen = (graph_ch == 1u) ? variants_1ch[v].total_len : variants_2ch[v].total_len;
		const char *tag = (graph_ch == 1u) ? variants_1ch[v].tag : variants_2ch[v].tag;
		uint32_t len = venice_graph_build_mf_pcm(buf, sizeof(buf), graph_ch, pay_sz, u32_tail, tlen);
		if (v == 0u) {
			venice_graph_dump_hex_lines("VENICE-ADSP-MFHEX", buf, len, 36u);
		}
		ok = venice_graph_send_mf_raw(tag, buf, len, wait_ms, &rop, &rst);
		if (ok && rst == 0u) {
			if (op_out != NULL) *op_out = rop;
			if (st_out != NULL) *st_out = rst;
			return true;
		}
	}
	if (op_out != NULL) *op_out = rop;
	if (st_out != NULL) *st_out = rst;
	return ok;
}

static void
venice_graph_emit_wr_fail_tl(uint32_t idx, uint32_t seq, int rc, uint32_t st, uint32_t elapsed_ms)
{
	uint32_t cb_fsr = v_graph.smmu_fsr;
	uint32_t sgfsr = v_graph.smmu_sgfsr;
	if (v_graph.smmu_on && v_graph.smmu_glob_va != 0) {
		sgfsr = venice_graph_smmu_rd32(v_graph.smmu_glob_va, V_SMMU_SGFSR);
		if (v_graph.smmu_cb_map != 0) {
			cb_fsr = venice_graph_smmu_rd32(v_graph.smmu_cb_map + v_graph.smmu_cb_off, V_SMMU_CB_FSR);
		}
	}
	uint32_t wcnt = __atomic_load_n(&venice_gpr_st.data_wr_dt_cnt, __ATOMIC_ACQUIRE);
	uint32_t ecnt = __atomic_load_n(&venice_gpr_st.graph_evt_cnt, __ATOMIC_ACQUIRE);
	uint32_t clk_hz = __atomic_load_n(&venice_gpr_st.prm_clk_hz_held, __ATOMIC_ACQUIRE);
	hakios_tl("VENICE-ADSP-WRFAIL: idx=%u seq=%u rc=%d st=0x%x ms=%u stereo=%u hw_ch=%u g_ch=%u fbytes=%u unmute=%u tone=%u slots=%u clk=%u b11=[0x%x,0x%x,0x%x,0x%x,0x%x,0x%x] wdone=%u evt=(%u,0x%x,%u,0x%x) fsr=(0x%x,0x%x)\n",
	    idx, seq, rc, st, elapsed_ms,
	    v_graph.stereo_mode != 0u ? 1u : 0u, v_graph.hw_ch, v_graph.graph_ch, v_graph.frame_bytes,
	    v_graph.sink_unmute != 0u ? 1u : 0u, v_graph.tone_mode != 0u ? 1u : 0u,
	    v_graph.qaif_slots, clk_hz,
	    v_graph.b11_words[0], v_graph.b11_words[1], v_graph.b11_words[2],
	    v_graph.b11_words[3], v_graph.b11_words[4], v_graph.b11_words[6],
	    wcnt, ecnt, venice_gpr_st.graph_evt_op, venice_gpr_st.graph_evt_tok,
	    venice_gpr_st.graph_evt_w[0], cb_fsr, sgfsr);
}

static bool
venice_graph_send_wr_buf_ex(uint32_t slice_off, uint32_t nbytes, uint32_t wait_ms, uint32_t *done_st,
    bool trace, bool sample_in_flight, uint32_t *seq_out, int *rc_out, uint32_t *ms_out)
{
	uint8_t pkt[24 + 44];
	uint64_t buf_dsp = v_graph.dsp_addr + slice_off;
	uint32_t w0 = VENICE_GPR_HDR_WORD0((uint32_t)sizeof(pkt));
	uint32_t sp = VENICE_GPR_PORT_GRAPH_CLIENT;
	uint32_t dp = VENICE_AR_IID_WR_SHMEM_EP;
	uint32_t tok = __atomic_add_fetch(&venice_gpr_st.graph_seq, 1u, __ATOMIC_RELAXED);
	uint32_t op = VENICE_DATA_CMD_WR_SHMEM_EP_DATA_V2;
	uint32_t lsw = (uint32_t)buf_dsp, msw = (uint32_t)(buf_dsp >> 32);

	if (done_st != NULL) *done_st = 0u;
	if (seq_out != NULL) *seq_out = tok;
	if (rc_out != NULL) *rc_out = 0;
	if (ms_out != NULL) *ms_out = 0u;
	if (!v_graph.mem_mapped || v_graph.buf_va == 0 || slice_off + nbytes > VENICE_GRAPH_BUF_BYTES) {
		if (rc_out != NULL) *rc_out = -EINVAL;
		return false;
	}
	FlushPoC_DcacheRegion(v_graph.buf_va + slice_off, nbytes);

	bzero(pkt, sizeof(pkt));
	memcpy(pkt + 0u, &w0, 4u);
	pkt[4] = VENICE_GPR_DOMAIN_ADSP;
	pkt[5] = VENICE_GPR_DOMAIN_APPS;
	memcpy(pkt + 8u, &sp, 4u);
	memcpy(pkt + 12u, &dp, 4u);
	memcpy(pkt + 16u, &tok, 4u);
	memcpy(pkt + 20u, &op, 4u);
	memcpy(pkt + 24u, &lsw, 4u);
	memcpy(pkt + 28u, &msw, 4u);
	memcpy(pkt + 32u, &v_graph.mem_map_handle, 4u);
	memcpy(pkt + 36u, &nbytes, 4u);

	uint32_t before = __atomic_load_n(&venice_gpr_st.data_wr_done, __ATOMIC_ACQUIRE);
	__atomic_store_n(&venice_gpr_st.graph_rsp, false, __ATOMIC_RELEASE);
	if (trace) {
		tell("VENICE-ADSP-GTRACE: step=wr tx op=0x%x seq=%u len=%u oob=0\n", op, tok, (uint32_t)sizeof(pkt));
	}
	uint64_t t0 = now_us();
	__atomic_add_fetch(&venice_gpr_st.data_wr_tx_cnt, 1u, __ATOMIC_ACQ_REL);
	int send_rc = glink_send(&glink.channel[CHANNEL_GPR], pkt, sizeof(pkt));
	if (send_rc != 0) {
		__atomic_sub_fetch(&venice_gpr_st.data_wr_tx_cnt, 1u, __ATOMIC_ACQ_REL);
		uint32_t elapsed = (uint32_t)((now_us() - t0) / 1000u);
		if (rc_out != NULL) *rc_out = -send_rc;
		if (ms_out != NULL) *ms_out = elapsed;
		if (trace) {
			tell("VENICE-ADSP-GTRACE: step=wr op=0x%x seq=%u len=%u oob=0 rc=%d rsp=0x0 st=0x0 ms=%u\n",
			    op, tok, (uint32_t)sizeof(pkt), -send_rc, elapsed);
		}
		return false;
	}
	if (sample_in_flight) {
		/* Sample LPI GPIO IO while the DMA write buffer is actively in-flight on ADSP */
		venice_adsp_lpi_sample_io("in_flight");
	}
	for (uint32_t ms = 0u; ms < wait_ms && !glink.broken && !glink.given_up; ms++) {
		if (__atomic_load_n(&venice_gpr_st.data_wr_done, __ATOMIC_ACQUIRE) != before) {
			uint32_t st = __atomic_load_n(&venice_gpr_st.data_wr_err, __ATOMIC_ACQUIRE);
			uint32_t dlsw = venice_gpr_st.data_wr_lsw;
			uint32_t dmsw = venice_gpr_st.data_wr_msw;
			uint32_t dhdl = venice_gpr_st.data_wr_hdl;
			uint32_t dlen = venice_gpr_st.data_wr_pay_len;
			uint32_t elapsed = (uint32_t)((now_us() - t0) / 1000u);
			uint8_t raw[32];
			memcpy(raw, venice_gpr_st.data_wr_pay, sizeof(raw));
			if (done_st != NULL) *done_st = st;
			if (rc_out != NULL) *rc_out = 0;
			if (ms_out != NULL) *ms_out = elapsed;
			if (trace) {
				static const char hx[] = "0123456789abcdef";
				char hex[65];
				uint32_t hn = dlen < 32u ? dlen : 32u;
				for (uint32_t hi = 0u; hi < hn; hi++) {
					hex[hi * 2u] = hx[raw[hi] >> 4];
					hex[hi * 2u + 1u] = hx[raw[hi] & 0xfu];
				}
				hex[hn * 2u] = '\0';
				tell("VENICE-ADSP-WDONE: seq=%u len=%u lsw=0x%x msw=0x%x hdl=0x%x st=0x%x hex=%s\n",
				    tok, dlen, dlsw, dmsw, dhdl, st, hn > 0u ? hex : "-");
				tell("VENICE-ADSP-GTRACE: step=wr op=0x%x seq=%u len=%u oob=0 rc=0 rsp=0x%x st=0x%x ms=%u\n",
				    op, tok, (uint32_t)sizeof(pkt), VENICE_DATA_CMD_RSP_WR_DATA_DONE_V2, st, elapsed);
			}
			return true;
		}
		if (__atomic_load_n(&venice_gpr_st.graph_rsp, __ATOMIC_ACQUIRE)) {
			uint32_t st = __atomic_load_n(&venice_gpr_st.graph_status, __ATOMIC_ACQUIRE);
			uint32_t elapsed = (uint32_t)((now_us() - t0) / 1000u);
			if (done_st != NULL) *done_st = st;
			if (rc_out != NULL) *rc_out = 0;
			if (ms_out != NULL) *ms_out = elapsed;
			if (trace) {
				tell("VENICE-ADSP-GTRACE: step=wr op=0x%x seq=%u len=%u oob=0 rc=0 rsp=0x%x st=0x%x ms=%u\n",
				    op, tok, (uint32_t)sizeof(pkt), __atomic_load_n(&venice_gpr_st.graph_rsp_op, __ATOMIC_ACQUIRE),
				    st, elapsed);
			}
			return false;
		}
		sleep_ms(1);
	}
	uint32_t elapsed = (uint32_t)((now_us() - t0) / 1000u);
	if (rc_out != NULL) *rc_out = -ETIMEDOUT;
	if (ms_out != NULL) *ms_out = elapsed;
	if (trace) {
		tell("VENICE-ADSP-GTRACE: step=wr op=0x%x seq=%u len=%u oob=0 rc=%d rsp=0x0 st=0x0 ms=%u\n",
		    op, tok, (uint32_t)sizeof(pkt), -ETIMEDOUT, elapsed);
	}
	return false;
}

static bool
venice_graph_wr_post(uint32_t slice_off, uint32_t nbytes, uint32_t *tok_out)
{
	uint8_t pkt[24 + 44];
	uint64_t buf_dsp = v_graph.dsp_addr + slice_off;
	uint32_t w0 = VENICE_GPR_HDR_WORD0((uint32_t)sizeof(pkt));
	uint32_t sp = VENICE_GPR_PORT_GRAPH_CLIENT;
	uint32_t dp = VENICE_AR_IID_WR_SHMEM_EP;
	uint32_t tok = __atomic_add_fetch(&venice_gpr_st.graph_seq, 1u, __ATOMIC_RELAXED);
	uint32_t op = VENICE_DATA_CMD_WR_SHMEM_EP_DATA_V2;
	uint32_t lsw = (uint32_t)buf_dsp, msw = (uint32_t)(buf_dsp >> 32);

	if (tok_out != NULL) *tok_out = tok;
	if (!v_graph.mem_mapped || v_graph.buf_va == 0 || slice_off + nbytes > VENICE_GRAPH_BUF_BYTES) {
		return false;
	}
	FlushPoC_DcacheRegion(v_graph.buf_va + slice_off, nbytes);

	bzero(pkt, sizeof(pkt));
	memcpy(pkt + 0u, &w0, 4u);
	pkt[4] = VENICE_GPR_DOMAIN_ADSP;
	pkt[5] = VENICE_GPR_DOMAIN_APPS;
	memcpy(pkt + 8u, &sp, 4u);
	memcpy(pkt + 12u, &dp, 4u);
	memcpy(pkt + 16u, &tok, 4u);
	memcpy(pkt + 20u, &op, 4u);
	memcpy(pkt + 24u, &lsw, 4u);
	memcpy(pkt + 28u, &msw, 4u);
	memcpy(pkt + 32u, &v_graph.mem_map_handle, 4u);
	memcpy(pkt + 36u, &nbytes, 4u);

	__atomic_add_fetch(&venice_gpr_st.data_wr_tx_cnt, 1u, __ATOMIC_ACQ_REL);
	if (glink_send_until(&glink.channel[CHANNEL_GPR], pkt, sizeof(pkt), &v_graph.drain_until_us) != 0) {
		__atomic_sub_fetch(&venice_gpr_st.data_wr_tx_cnt, 1u, __ATOMIC_ACQ_REL);
		return false;
	}
	return true;
}

static bool
venice_graph_wr_wait(uint32_t before_done, uint32_t before_err_cnt, uint32_t tx_cnt,
    uint32_t max_inflight, uint32_t wait_ms, uint32_t *done_out, uint32_t *err_out)
{
	uint64_t start_us = now_us();
	uint64_t deadline_us = start_us + (uint64_t)wait_ms * 1000ULL;

	while (!glink.broken && !glink.given_up) {
		if (__atomic_load_n(&v_graph.feeder_stop, __ATOMIC_ACQUIRE)) {
			uint64_t until = __atomic_load_n(&v_graph.drain_until_us, __ATOMIC_ACQUIRE);
			if (until <= 1u) return false;
			if (until < deadline_us) deadline_us = until;
		}
		/* WDONE publishes the status before incrementing data_wr_done. */
		uint32_t raw_done = __atomic_load_n(&venice_gpr_st.data_wr_done, __ATOMIC_ACQUIRE);
		uint32_t done_rel = raw_done - before_done;
		if (done_out != NULL) *done_out = done_rel;
		uint32_t cur_err_cnt = __atomic_load_n(&venice_gpr_st.data_wr_err_cnt, __ATOMIC_ACQUIRE);
		if (cur_err_cnt != before_err_cnt) {
			uint32_t fe = __atomic_load_n(&venice_gpr_st.data_wr_first_err, __ATOMIC_ACQUIRE);
			if (err_out != NULL) *err_out = fe != 0u ? fe : 1u;
			return false;
		}
		if ((tx_cnt - done_rel) <= max_inflight) {
			return true;
		}
		uint64_t now = now_us();
		if (now >= deadline_us) {
			break;
		}
		uint64_t rem_us = deadline_us - now;
		if (rem_us > 25000ULL) {
			rem_us = 25000ULL; /* bounded fallback against missed IRQ / link drop */
		}
		assert_wait_timeout((event_t)&venice_gpr_st.data_wr_done, THREAD_UNINT, (uint32_t)rem_us, NSEC_PER_USEC);
		if ((!__atomic_load_n(&v_graph.feeder_stop, __ATOMIC_ACQUIRE) ||
		     __atomic_load_n(&v_graph.drain_until_us, __ATOMIC_ACQUIRE) > now_us()) &&
		    !glink.broken && !glink.given_up &&
		    __atomic_load_n(&venice_gpr_st.data_wr_done, __ATOMIC_ACQUIRE) == raw_done &&
		    __atomic_load_n(&venice_gpr_st.data_wr_err_cnt, __ATOMIC_ACQUIRE) == before_err_cnt) {
			thread_block(THREAD_CONTINUE_NULL);
		} else {
			clear_wait(current_thread(), THREAD_AWAKENED);
		}
	}
	if (err_out != NULL) *err_out = 0xffu;
	return false;
}

static uint32_t
venice_graph_vol_q15(uint32_t below, bool muted)
{
	/* Pure-integer Q15 attenuation from eighths of a dB (0 -> 32768, 960 -> 0) */
	static const uint16_t db_q15[6] = { 32768u, 29205u, 26029u, 23198u, 20675u, 18427u };
	static const uint16_t eig_q15[8] = { 32768u, 32300u, 31838u, 31383u, 30934u, 30492u, 30056u, 29627u };
	if (muted || below >= 960u) {
		return 0u;
	}
	if (below == 0u) {
		return 32768u;
	}
	uint32_t whole = below >> 3;
	uint32_t halvings = whole / 6u;
	if (halvings >= 16u) {
		return 0u;
	}
	uint32_t rem = whole % 6u;
	uint32_t s = ((uint32_t)db_q15[rem] * (uint32_t)eig_q15[below & 7u]) >> 15;
	return s >> halvings;
}

/* Strictly non-blocking SPSC lock-free ring sink called under audio.c's audio_lock */
static uint32_t
venice_adsp_audio_sink(const int16_t *frames, uint32_t count)
{
	uint32_t room = 0u, take = 0u;
	int16_t *ring = __atomic_load_n(&v_graph.sink_ring, __ATOMIC_ACQUIRE);

	if (!__atomic_load_n(&v_graph.started, __ATOMIC_ACQUIRE) ||
	    !__atomic_load_n(&v_graph.feeder_runs, __ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&v_graph.feeder_stop, __ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&v_graph.sink_wr_err, __ATOMIC_ACQUIRE) != 0u ||
	    ring == NULL || frames == NULL || count == 0u) {
		return 0u;
	}
	uint64_t head = __atomic_load_n(&v_graph.sink_head, __ATOMIC_RELAXED);
	uint64_t tail = __atomic_load_n(&v_graph.sink_tail, __ATOMIC_ACQUIRE);
	uint64_t used = head - tail;
	if (used < VENICE_SINK_RING_FRAMES) {
		room = VENICE_SINK_RING_FRAMES - (uint32_t)used;
	}
	take = count < room ? count : room;
	if (take != 0u) {
		uint32_t at = (uint32_t)(head % VENICE_SINK_RING_FRAMES);
		uint32_t first = VENICE_SINK_RING_FRAMES - at;
		if (first > take) first = take;
		memcpy(ring + at * HAKIOS_AUDIO_CHANNELS, frames, first * HAKIOS_AUDIO_CHANNELS * sizeof(*ring));
		if (take > first) {
			memcpy(ring, frames + first * HAKIOS_AUDIO_CHANNELS, (take - first) * HAKIOS_AUDIO_CHANNELS * sizeof(*ring));
		}
		venice_pcm_timing(&v_graph.cadence, take, (uint32_t)used,
		    VENICE_SINK_PERIOD_FRAMES, VENICE_SINK_PERIOD_US, now_us());
		__atomic_add_fetch(&v_graph.sink_frames_in, take, __ATOMIC_RELAXED);
		__atomic_store_n(&v_graph.sink_head, head + take, __ATOMIC_RELEASE);
		uint32_t prl = v_graph.preroll_frames != 0u ? v_graph.preroll_frames : VENICE_SINK_PREROLL_FRAMES;
		/* A writer may complete pre-roll (default 3840 frames) or hit the pre-roll mark. */
		if (head - __atomic_load_n(&v_graph.sink_tail, __ATOMIC_ACQUIRE) < prl ||
		    (used < prl && used + take >= prl)) {
			thread_wakeup((event_t)&v_graph.sink_head);
		}
	}
	if (take < count) {
		__atomic_add_fetch(&v_graph.sink_dropped, count - take, __ATOMIC_RELAXED);
	}
	return take;
}

/* Lockless ring kick callback registered with audio-v7: always advance
 * zc_kick_seq with SEQ_CST before checking feeder_idle (Dekker-safe with
 * venice_zc_wait_more) so no wakeup can ever be lost. */
static void
venice_adsp_ring_kick(void)
{
	__atomic_add_fetch(&v_graph.zc_kick_seq, 1u, __ATOMIC_SEQ_CST);
	if (__atomic_load_n(&v_graph.feeder_idle, __ATOMIC_SEQ_CST) &&
	    __atomic_load_n(&v_graph.feeder_runs, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&v_graph.feeder_stop, __ATOMIC_ACQUIRE)) {
		__atomic_add_fetch(&v_graph.zc_kicks_woken, 1u, __ATOMIC_RELAXED);
		thread_wakeup((event_t)&v_graph.sink_head);
	} else {
		__atomic_add_fetch(&v_graph.zc_kicks_skipped, 1u, __ATOMIC_RELAXED);
	}
}

static void
venice_pcm_sleep_zc(uint64_t head, uint32_t kick_seq, uint32_t us)
{
	assert_wait_timeout((event_t)&v_graph.sink_head, THREAD_UNINT, us, NSEC_PER_USEC);
	if (!__atomic_load_n(&v_graph.feeder_stop, __ATOMIC_ACQUIRE) &&
	    !glink.broken && !glink.given_up &&
	    __atomic_load_n(&v_graph.sink_head, __ATOMIC_ACQUIRE) == head &&
	    __atomic_load_n(&v_graph.zc_kick_seq, __ATOMIC_SEQ_CST) == kick_seq) {
		thread_block(THREAD_CONTINUE_NULL);
	} else {
		clear_wait(current_thread(), THREAD_AWAKENED);
	}
}

static uint32_t
venice_zc_pull_more(uint32_t *zc_rd, uint32_t *zc_staged)
{
	uint32_t pulled = 0u;
	uint32_t prl = v_graph.preroll_frames != 0u ? v_graph.preroll_frames : VENICE_SINK_PREROLL_FRAMES;
	if (hakios_audio_ring_pull == NULL) {
		return 0u;
	}
	while (*zc_staged < prl && !__atomic_load_n(&v_graph.feeder_stop, __ATOMIC_ACQUIRE)) {
		uint32_t wr = *zc_rd + *zc_staged;
		if (wr >= VENICE_SINK_PREROLL_MAX_FRAMES) {
			wr -= VENICE_SINK_PREROLL_MAX_FRAMES;
		}
		uint32_t space = prl - *zc_staged;
		uint32_t contig = VENICE_SINK_PREROLL_MAX_FRAMES - wr;
		if (contig > space) {
			contig = space;
		}
		uint32_t got = hakios_audio_ring_pull(
		    &v_graph.zc_stage[wr * HAKIOS_AUDIO_CHANNELS], contig);
		if (got == 0u) {
			break;
		}
		*zc_staged += got;
		pulled += got;
		__atomic_add_fetch(&v_graph.zc_pull_frames, got, __ATOMIC_RELAXED);
		__atomic_add_fetch(&v_graph.sink_frames_in, got, __ATOMIC_RELAXED);
		if (got < contig) {
			break;
		}
	}
	return pulled;
}

static void
venice_zc_wait_more(uint64_t head, uint32_t wait_us, uint32_t *zc_rd, uint32_t *zc_staged,
    bool allow_zc_pull)
{
	uint32_t kick_seq = __atomic_load_n(&v_graph.zc_kick_seq, __ATOMIC_SEQ_CST);
	__atomic_store_n(&v_graph.feeder_idle, true, __ATOMIC_SEQ_CST);
	if (__atomic_load_n(&v_graph.feeder_stop, __ATOMIC_ACQUIRE) ||
	    glink.broken || glink.given_up ||
	    __atomic_load_n(&v_graph.sink_head, __ATOMIC_ACQUIRE) != head ||
	    __atomic_load_n(&v_graph.zc_kick_seq, __ATOMIC_SEQ_CST) != kick_seq) {
		__atomic_store_n(&v_graph.feeder_idle, false, __ATOMIC_SEQ_CST);
		return;
	}
	if (allow_zc_pull && venice_zc_pull_more(zc_rd, zc_staged) > 0u) {
		__atomic_store_n(&v_graph.feeder_idle, false, __ATOMIC_SEQ_CST);
		return;
	}
	venice_pcm_sleep_zc(head, kick_seq, wait_us);
	__atomic_store_n(&v_graph.feeder_idle, false, __ATOMIC_SEQ_CST);
}

static inline void
venice_sink_note_data_resumed(uint64_t now)
{
	if (v_graph.sink_last_pad_open) {
		if (now >= v_graph.sink_last_pad_us &&
		    (now - v_graph.sink_last_pad_us) < VENICE_ZC_MID_PAD_WINDOW_US) {
			if (v_graph.sink_short_eos > 0u) {
				v_graph.sink_short_eos--;
			}
			v_graph.sink_short_mid++;
			if (v_graph.wfm.pending_eos_pad_frames > 0u) {
				venice_wfm_add_zero_run(v_graph.wfm.pending_eos_pad_frames);
				v_graph.wfm.pending_eos_pad_frames = 0u;
			}
		} else {
			v_graph.wfm.pending_eos_pad_frames = 0u;
		}
		v_graph.sink_last_pad_open = false;
	}
}

static void
venice_adsp_wdone_sleep(uint32_t raw_done, uint64_t head, uint32_t us)
{
	assert_wait_timeout((event_t)&venice_gpr_st.data_wr_done, THREAD_UNINT, us, NSEC_PER_USEC);
	if (!__atomic_load_n(&v_graph.feeder_stop, __ATOMIC_ACQUIRE) &&
	    !glink.broken && !glink.given_up &&
	    __atomic_load_n(&venice_gpr_st.data_wr_done, __ATOMIC_ACQUIRE) == raw_done &&
	    __atomic_load_n(&v_graph.sink_head, __ATOMIC_ACQUIRE) == head) {
		thread_block(THREAD_CONTINUE_NULL);
	} else {
		clear_wait(current_thread(), THREAD_AWAKENED);
	}
}

static inline void
venice_limiter_note_step(int32_t in, int32_t prior_in, int32_t out, int32_t prior_out,
    bool period_start)
{
	/* Q15 stereo values and their differences fit exactly in int32_t.
	 * Measure the same sample pair at the limiter input and output. */
	uint32_t a = in > prior_in ? (uint32_t)in - (uint32_t)prior_in :
	    (uint32_t)prior_in - (uint32_t)in;
	uint32_t b = out > prior_out ? (uint32_t)out - (uint32_t)prior_out :
	    (uint32_t)prior_out - (uint32_t)out;
	if (a > v_graph.pre_peak_step) v_graph.pre_peak_step = a;
	if (b > v_graph.post_peak_step) v_graph.post_peak_step = b;
	if (a > VENICE_PCM_AUDIT_STEP_THRESH && v_graph.pre_big != UINT32_MAX) v_graph.pre_big++;
	if (b > VENICE_PCM_AUDIT_STEP_THRESH) {
		if (v_graph.post_big != UINT32_MAX) v_graph.post_big++;
		if (a <= VENICE_PCM_AUDIT_STEP_THRESH && v_graph.new_big != UINT32_MAX) v_graph.new_big++;
		if (period_start && v_graph.period_big != UINT32_MAX) v_graph.period_big++;
	}
}

static void
venice_adsp_sink_feeder(void *parameter __unused, wait_result_t result __unused)
{
	uint32_t before_done = __atomic_load_n(&venice_gpr_st.data_wr_done, __ATOMIC_ACQUIRE);
	uint32_t before_err_cnt = __atomic_load_n(&venice_gpr_st.data_wr_err_cnt, __ATOMIC_ACQUIRE);
	uint32_t tx_cnt = 0u;
	uint32_t err_code = 0u;
	uint32_t wait_ms = v_graph.wait_ms != 0u ? v_graph.wait_ms : 200u;
	struct venice_partial_pcm partial = {0};
	struct venice_zc_pacer zc_pacer = {0};
	int16_t rec_stage[VENICE_SINK_PERIOD_FRAMES * HAKIOS_AUDIO_CHANNELS];
	uint32_t zc_rd = 0u;
	uint32_t zc_staged = 0u;
	bool wfm_primed = false;
	bool preroll_filled = false;
	bool was_idle = true;
	bool have_step = false;
	int32_t old_in_l = 0, old_in_r = 0, old_out_l = 0, old_out_r = 0;
	const bool observe_steps = v_graph.mi_wire >= 3u;
	bool watch_idle = observe_steps && v_graph.codec_ready;
	struct venice_limit_meter meter = { 0 };
	uint32_t run_peak = 0u, run_frames = 0u, before_big = 0u, before_zdrop = 0u;
	uint64_t drained_us = 0u;
	uint32_t drained_kick = 0u;
	venice_zc_pacer_reset(&zc_pacer);

	bool draining = false;
	while (__atomic_load_n(&v_graph.started, __ATOMIC_ACQUIRE) &&
	       !glink.broken && !glink.given_up) {
		if (__atomic_load_n(&v_graph.feeder_stop, __ATOMIC_ACQUIRE)) {
			uint64_t until = __atomic_load_n(&v_graph.drain_until_us, __ATOMIC_ACQUIRE);
			if (until <= 1u) break;
			if (!draining) {
				draining = true;
				v_graph.stop_staged = zc_staged;
			}
			if (!zc_staged) {
				/* fed is submission only. Require the last WDONE before
				 * reporting a drain, including any preceding full periods. */
				if (!venice_graph_wr_wait(before_done, before_err_cnt, tx_cnt,
				    0u, wait_ms, NULL, &err_code))
					__atomic_store_n(&v_graph.sink_wr_err,
					    err_code ? err_code : 0xffu, __ATOMIC_RELEASE);
				break;
			}
			if (now_us() >= until) {
				__atomic_store_n(&v_graph.sink_wr_err, 0xffu, __ATOMIC_RELEASE);
				break;
			}
		}
		int16_t *ring = __atomic_load_n(&v_graph.sink_ring, __ATOMIC_ACQUIRE);
		uint64_t head = __atomic_load_n(&v_graph.sink_head, __ATOMIC_ACQUIRE);
		uint64_t tail = __atomic_load_n(&v_graph.sink_tail, __ATOMIC_RELAXED);
		uint32_t avail = (uint32_t)(head - tail);
		uint32_t raw_done = __atomic_load_n(&venice_gpr_st.data_wr_done, __ATOMIC_ACQUIRE);
		uint32_t done_now = raw_done - before_done;
		bool inflight_empty = (tx_cnt == done_now);
		bool use_zc = false;

		__atomic_store_n(&v_pm_inflight, tx_cnt >= done_now ? (tx_cnt - done_now) : 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&v_pm_zc_staged, zc_staged, __ATOMIC_RELEASE);

		if (zc_staged > 0u || (avail == 0u && hakios_audio_ring_pull != NULL)) {
			(void)venice_zc_pull_more(&zc_rd, &zc_staged);
			__atomic_store_n(&v_pm_zc_staged, zc_staged, __ATOMIC_RELEASE);
			if (zc_staged > 0u) {
				use_zc = true;
			}
		}

		if ((ring != NULL && avail != 0u) || use_zc) {
			uint64_t now = now_us();
			bool eos_timeout = false;
			bool stopping = __atomic_load_n(&v_graph.feeder_stop, __ATOMIC_ACQUIRE);
			bool bt_route = venice_adsp_bt_route_active();
			if (!stopping && !bt_route && __atomic_load_n(&v_pm_standby, __ATOMIC_ACQUIRE) != 0u) {
				/* Incoming audio while screen-off automatically wakes active-route amp(s) outside locks. */
				(void)venice_adsp_pm_exit_standby();
			}
			__atomic_store_n(&v_graph.feeder_idle, false, __ATOMIC_SEQ_CST);
			venice_sink_note_data_resumed(now);

			uint32_t prl = v_graph.preroll_frames != 0u ? v_graph.preroll_frames : VENICE_SINK_PREROLL_FRAMES;
			if (use_zc) {
				uint32_t wait_us = venice_zc_pacer_wait_ex(&zc_pacer, zc_staged, inflight_empty,
				    stopping, VENICE_SINK_PERIOD_FRAMES, prl,
				    VENICE_ZC_PREROLL_TIMEOUT_US, VENICE_ZC_PARTIAL_TIMEOUT_US, now, &eos_timeout);
				if (wait_us == VENICE_ZC_WAIT_WDONE) {
					venice_adsp_wdone_sleep(raw_done, head, 25000u);
					continue;
				}
				if (wait_us != 0u) {
					venice_zc_wait_more(head, wait_us, &zc_rd, &zc_staged, true);
					continue;
				}
			} else {
				uint32_t wait_us = venice_partial_wait(&partial, &v_graph.cadence, avail,
				    VENICE_SINK_PERIOD_FRAMES, VENICE_SINK_PERIOD_US, now);
				if (wait_us == 0u && zc_pacer.preroll_pending) {
					if (avail >= VENICE_SINK_PERIOD_FRAMES) {
						uint32_t p_wait = venice_zc_pacer_wait(&zc_pacer, avail, inflight_empty,
						    stopping, VENICE_SINK_PERIOD_FRAMES, prl,
						    VENICE_ZC_PREROLL_TIMEOUT_US, now, &eos_timeout);
						if (p_wait != 0u && p_wait != VENICE_ZC_WAIT_WDONE) {
							wait_us = p_wait;
						}
					} else {
						/* venice_partial_wait already held idle >= 10 ms for this short chime. */
						zc_pacer.preroll_pending = false;
						zc_pacer.preroll_seeded = false;
						zc_pacer.preroll_frames = 0u;
						eos_timeout = true;
					}
				} else if (avail >= prl) {
					zc_pacer.preroll_pending = false;
					zc_pacer.preroll_seeded = false;
					zc_pacer.preroll_frames = 0u;
				} else if (wait_us == 0u && avail < VENICE_SINK_PERIOD_FRAMES) {
					eos_timeout = true;
				}
				if (wait_us != 0u) {
					venice_zc_wait_more(head, wait_us, &zc_rd, &zc_staged, false);
					continue;
				}
			}
			/* Pipeline up to max_inflight=10 pending (10 x 10 ms = 100 ms max in flight; wr_wait uses <=). */
			if (!venice_graph_wr_wait(before_done, before_err_cnt, tx_cnt,
			    VENICE_GRAPH_MAX_INFLIGHT - 1u, wait_ms, NULL, &err_code)) {
				__atomic_store_n(&v_graph.sink_wr_err, err_code, __ATOMIC_RELEASE);
				break;
			}
			/* Freeze at the next loop edge if stop raced with the wait.
			 * A pull which was already in progress belongs to this tail. */
			if (!draining && __atomic_load_n(&v_graph.feeder_stop, __ATOMIC_ACQUIRE))
				continue;
			uint32_t take_n;
			uint32_t cur_avail;
			if (!use_zc) {
				/* More PCM can arrive while waiting for WDONE. */
				avail = (uint32_t)(__atomic_load_n(&v_graph.sink_head, __ATOMIC_ACQUIRE) - tail);
				cur_avail = avail;
				take_n = avail >= VENICE_SINK_PERIOD_FRAMES ? VENICE_SINK_PERIOD_FRAMES : avail;
			} else {
				uint32_t got_more = venice_zc_pull_more(&zc_rd, &zc_staged);
				stopping = __atomic_load_n(&v_graph.feeder_stop, __ATOMIC_ACQUIRE);
				if (!draining && stopping) continue;
				if (!stopping && got_more > 0u && zc_staged < VENICE_SINK_PERIOD_FRAMES) {
					/* Fresh frames arrived right as wait finished; never zero-pad them. */
					continue;
				}
				cur_avail = zc_staged;
				take_n = zc_staged >= VENICE_SINK_PERIOD_FRAMES ? VENICE_SINK_PERIOD_FRAMES : zc_staged;
			}
			bool eos_draining = eos_timeout || (cur_avail < VENICE_SINK_PERIOD_FRAMES);
			uint32_t done_pre = __atomic_load_n(&venice_gpr_st.data_wr_done, __ATOMIC_ACQUIRE) - before_done;
			uint32_t inflight_pre = (tx_cnt >= done_pre) ? (tx_cnt - done_pre) : 0u;
			venice_wfm_note_inflight(&v_graph.wfm, inflight_pre, wfm_primed, preroll_filled,
			    cur_avail, eos_draining, stopping, VENICE_SINK_PERIOD_FRAMES);
			uint32_t slice_off = (tx_cnt & VENICE_GRAPH_PCM_MASK) * 4096u;
			int16_t *dst = (int16_t *)(v_graph.buf_va + slice_off);
			uint32_t below = 0u, vgen = 0u;
			bool muted = false;
			uint32_t q15 = 32768u;
			bool any_nz = false;
			bool want_rec = (hakios_audio_recording_fed != NULL && hakios_audio_record_fed != NULL &&
			    hakios_audio_recording_fed());
			if (hakios_audio_volume(&below, &muted, &vgen)) {
				q15 = venice_graph_vol_q15(below, muted);
				v_graph.sink_vol_below = below;
				v_graph.sink_vol_muted = muted;
				v_graph.sink_vol_gen = vgen;
			}
			if (bt_route) {
				q15 = 0u;
			}
			uint32_t ch = v_graph.graph_ch == 1u ? 1u : 2u;
			uint32_t active_route = __atomic_load_n(&v_pm_active_route, __ATOMIC_ACQUIRE);
			bool earpiece_cap = (active_route == HAKIOS_AUDIO_ROUTE_EARPIECE);
			bool earpiece_mode = (ch == 2u && earpiece_cap);
			if (earpiece_cap && q15 > VENICE_EARPIECE_Q15_MAX) {
				q15 = VENICE_EARPIECE_Q15_MAX;
			}
			uint32_t fbytes = v_graph.frame_bytes != 0u ? v_graph.frame_bytes : VENICE_GRAPH_FRAME_BYTES;
			uint32_t at = use_zc ? 0u : (uint32_t)(tail % VENICE_SINK_RING_FRAMES);
			int32_t period_peak = 0;
			for (uint32_t i = 0u; i < take_n; i++) {
				int32_t l, r;
				if (use_zc) {
					uint32_t zidx = zc_rd + i;
					if (zidx >= VENICE_SINK_PREROLL_MAX_FRAMES) zidx -= VENICE_SINK_PREROLL_MAX_FRAMES;
					l = v_graph.zc_stage[zidx * HAKIOS_AUDIO_CHANNELS + 0u];
					r = v_graph.zc_stage[zidx * HAKIOS_AUDIO_CHANNELS + 1u];
				} else {
					uint32_t idx = at * HAKIOS_AUDIO_CHANNELS;
					if (++at == VENICE_SINK_RING_FRAMES) at = 0u;
					l = ring[idx + 0u];
					r = ring[idx + 1u];
				}
				if (q15 != 32768u) {
					l = (l * (int32_t)q15) >> 15;
					r = (r * (int32_t)q15) >> 15;
				}
				const int32_t in_l = l, in_r = r;
				if (v_graph.limiter_en != 0u && venice_soft_limit_stereo(&l, &r)) {
					v_graph.sink_lim_samples++;
				}
				if (watch_idle && v_graph.mi_wire == 4u)
					venice_limit_meter_add(&meter, in_l, in_r, l, r);
				if (observe_steps) {
					if (have_step) {
						venice_limiter_note_step(in_l, old_in_l, l, old_out_l, i == 0u);
						venice_limiter_note_step(in_r, old_in_r, r, old_out_r, i == 0u);
					}
					old_in_l = in_l;
					old_in_r = in_r;
					old_out_l = l;
					old_out_r = r;
					have_step = true;
				}
				if (l != 0 || r != 0) {
					any_nz = true;
				}
				if (want_rec) {
					rec_stage[i * 2u + 0u] = (int16_t)l;
					rec_stage[i * 2u + 1u] = (int16_t)r;
				}
				if (ch == 1u) {
					int16_t m = (int16_t)((l + r) >> 1);
					int32_t a = m < 0 ? -(int32_t)m : (int32_t)m;
					if (a > period_peak) period_peak = a;
					dst[i] = m;
				} else if (earpiece_mode) {
					/* Top earpiece receiver (0x40, slot 0): mono L+R; bottom 0x41 (slot 1) muted. */
					int16_t m = (int16_t)((l + r) >> 1);
					int32_t a = m < 0 ? -(int32_t)m : (int32_t)m;
					if (a > period_peak) period_peak = a;
					dst[i * 2u + 0u] = m;
					dst[i * 2u + 1u] = 0;
				} else {
					int16_t sl = (int16_t)l;
					int16_t sr = (int16_t)r;
					int32_t al = sl < 0 ? -(int32_t)sl : (int32_t)sl;
					int32_t ar = sr < 0 ? -(int32_t)sr : (int32_t)sr;
					if (al > period_peak) period_peak = al;
					if (ar > period_peak) period_peak = ar;
					dst[i * 2u + 0u] = sl;
					dst[i * 2u + 1u] = sr;
				}
			}
			if (watch_idle) {
				drained_us = 0u;
				if ((uint32_t)period_peak > run_peak) run_peak = (uint32_t)period_peak;
				if (run_frames <= UINT32_MAX - take_n) run_frames += take_n;
			}
			if (take_n < VENICE_SINK_PERIOD_FRAMES) {
				if (take_n > 0u && (eos_timeout || stopping)) {
					venice_eos_fade_out_i16(dst, take_n, ch, VENICE_SINK_PERIOD_FRAMES);
				}
				bzero(&dst[take_n * ch],
				    (VENICE_SINK_PERIOD_FRAMES - take_n) * ch * sizeof(int16_t));
			}
			if (want_rec && take_n > 0u) {
				hakios_audio_record_fed(rec_stage, take_n);
			}
			if (any_nz && (!v_graph.sink_first_nz_logged ||
			    period_peak > (v_graph.sink_peak_logged * 2 + 64))) {
				const char *ptag = !v_graph.sink_first_nz_logged ? "first_nz" : "max";
				v_graph.sink_peak_logged = period_peak;
				tell("VENICE-ADSP-PCM-PEAK: tag=%s n=%u peak=%d q15=%u ch=%u fbytes=%u\n",
				    ptag, take_n, period_peak, q15, ch, fbytes);
			}
			if (was_idle) {
				venice_gpr_wdone_note_idle();
				was_idle = false;
			}
			if (!venice_graph_wr_post(slice_off, fbytes, NULL)) {
				__atomic_store_n(&v_graph.sink_wr_err, 0xfeu, __ATOMIC_RELEASE);
				break;
			}
			uint32_t done_post = __atomic_load_n(&venice_gpr_st.data_wr_done, __ATOMIC_ACQUIRE) - before_done;
			uint32_t inflight_post = ((tx_cnt + 1u) >= done_post) ? ((tx_cnt + 1u) - done_post) : 0u;
			if (inflight_post > v_graph.wfm.inflight_max) {
				v_graph.wfm.inflight_max = inflight_post;
			}
			if (!zc_pacer.preroll_pending &&
			    inflight_post >= (prl / VENICE_SINK_PERIOD_FRAMES)) {
				preroll_filled = true;
			}
			if (inflight_post >= VENICE_GRAPH_MAX_INFLIGHT) {
				wfm_primed = true;
			}
			venice_wfm_record(dst, take_n, ch, VENICE_SINK_PERIOD_FRAMES, eos_timeout || stopping);
			venice_pcm_audit_record_ex(&v_graph.pcm_audit, dst, take_n, ch, VENICE_SINK_PERIOD_FRAMES,
			    eos_timeout, stopping, inflight_pre, any_nz, cur_avail);
			if (v_graph.pcm_audit.first_ev_type != VENICE_PCM_EV_NONE &&
			    v_graph.pcm_audit.pending_frames == 0u &&
			    !v_graph.pcm_audit.ev_logged) {
				v_graph.pcm_audit.ev_logged = true;
				venice_pcm_audit_emit();
			}
			uint64_t now_post = now_us();
			if (now_post >= v_graph.wfm.last_report_us &&
			    (now_post - v_graph.wfm.last_report_us) >= VENICE_WFM_TL_INTERVAL_US) {
				v_graph.wfm.last_report_us = now_post;
				venice_wfm_emit_tl("run");
			}
			if (use_zc) {
				zc_staged -= take_n;
				if (zc_staged == 0u) {
					zc_rd = 0u;
				} else {
					zc_rd += take_n;
					if (zc_rd >= VENICE_SINK_PREROLL_MAX_FRAMES) zc_rd -= VENICE_SINK_PREROLL_MAX_FRAMES;
				}
			} else {
				__atomic_store_n(&v_graph.sink_tail, tail + take_n, __ATOMIC_RELEASE);
			}
			v_graph.sink_periods++;
			if (take_n < VENICE_SINK_PERIOD_FRAMES) {
				v_graph.sink_short_periods++;
				if (any_nz) {
					v_graph.sink_short_nonzero++;
					if (eos_timeout || stopping) {
						v_graph.sink_short_eos++;
						if (!stopping) {
							v_graph.sink_last_pad_us = now_us();
							v_graph.sink_last_pad_open = true;
						}
					} else {
						v_graph.sink_short_mid++;
					}
				}
				v_graph.sink_padding += VENICE_SINK_PERIOD_FRAMES - take_n;
			}
			uint64_t fed_now = __atomic_add_fetch(&v_graph.sink_frames_fed, take_n, __ATOMIC_RELAXED);
			if (any_nz && !v_graph.sink_first_nz_logged) {
				v_graph.sink_first_nz_logged = true;
				tell("VENICE-ADSP-SINK-LIVE: first_fed=%llu in=%llu drop=%u vol_gen=%u below=%u muted=%u codec_ok=%u\n",
				    (unsigned long long)fed_now,
				    (unsigned long long)__atomic_load_n(&v_graph.sink_frames_in, __ATOMIC_RELAXED),
				    __atomic_load_n(&v_graph.sink_dropped, __ATOMIC_RELAXED),
				    v_graph.sink_vol_gen, v_graph.sink_vol_below,
				    v_graph.sink_vol_muted ? 1u : 0u, v_graph.codec_ready ? 1u : 0u);
			}
			tx_cnt++;
		} else {
			/* A failure on the final period has no next post to catch it. */
			if (__atomic_load_n(&venice_gpr_st.data_wr_err_cnt, __ATOMIC_ACQUIRE) != before_err_cnt) {
				err_code = __atomic_load_n(&venice_gpr_st.data_wr_first_err, __ATOMIC_ACQUIRE);
				__atomic_store_n(&v_graph.sink_wr_err, err_code ? err_code : 1u, __ATOMIC_RELEASE);
				break;
			}
			if (tx_cnt == done_now && zc_staged == 0u) {
				/* Only after all WDONEs, an empty ring, no staged PCM and
				 * at least 20ms idle across the existing 40ms wait. Never
				 * delay a pending write to take a snapshot. No new timer,
				 * hardware writes, or logging here. */
				if (watch_idle && run_frames && !avail) {
					uint64_t tick = now_us();
					uint32_t kick = __atomic_load_n(&v_graph.zc_kick_seq, __ATOMIC_SEQ_CST);
					if (!drained_us || kick != drained_kick) {
						drained_us = tick;
						drained_kick = kick;
					} else if (tick - drained_us >= 20000u &&
					    __atomic_load_n(&v_graph.sink_head, __ATOMIC_ACQUIRE) == head &&
					    !__atomic_load_n(&v_graph.feeder_stop, __ATOMIC_ACQUIRE)) {
						struct venice_amp_idle *a = &v_graph.amp_idle[v_graph.amp_idle_count];
						a->meter = meter;
						meter = (struct venice_limit_meter){ 0 };
						a->frames = run_frames;
						a->peak = run_peak;
						a->big = v_graph.post_big - before_big;
						a->zero_drops = v_graph.pcm_audit.zero_drops - before_zdrop;
						a->valid = venice_adsp_read_idle_irq(a, head, drained_kick);
						v_graph.amp_idle_count++;
						watch_idle = a->valid && v_graph.amp_idle_count < VENICE_AMP_IDLE_MAX;
						before_big = v_graph.post_big;
						before_zdrop = v_graph.pcm_audit.zero_drops;
						run_frames = run_peak = 0u;
						drained_us = 0u;
					}
				}
				/* Only enter idle sleep after both queues drain. Re-arm pre-roll and use
				 * Dekker-safe venice_zc_wait_more so no RING_KICK wakeup is ever lost. */
				venice_gpr_wdone_note_idle();
				wfm_primed = false;
				preroll_filled = false;
				was_idle = true;
				v_graph.wfm.seen_nz = false;
				v_graph.wfm.cur_zero_run = 0u;
				have_step = false;
				venice_pcm_audit_on_idle(&v_graph.pcm_audit);
				venice_zc_pacer_on_idle(&zc_pacer);
				venice_zc_wait_more(head, 40000u, &zc_rd, &zc_staged, true);
				continue;
			}
			/* Wait directly on WDONE interrupt instead of sleep_ms(2) polling. */
			venice_adsp_wdone_sleep(raw_done, head, 25000u);
		}
	}
	__atomic_store_n(&v_graph.feeder_idle, false, __ATOMIC_SEQ_CST);
	if (!__atomic_load_n(&v_graph.feeder_stop, __ATOMIC_ACQUIRE)) {
		if (__atomic_load_n(&v_graph.sink_wr_err, __ATOMIC_ACQUIRE) == 0u) {
			__atomic_store_n(&v_graph.sink_wr_err, 0xffu, __ATOMIC_RELEASE);
		}
		if (__atomic_exchange_n(&v_graph.kicker_registered, false, __ATOMIC_ACQ_REL) &&
		    hakios_audio_register_ring_kicker != NULL) {
			hakios_audio_register_ring_kicker(NULL);
		}
		if (__atomic_exchange_n(&v_graph.sink_registered, false, __ATOMIC_ACQ_REL)) {
			hakios_audio_set_sink("nothing", NULL);
		}
		tell("VENICE-ADSP-SINK: feeder stopped wr_err=0x%x\n",
		    __atomic_load_n(&v_graph.sink_wr_err, __ATOMIC_ACQUIRE));
	}
	if (__atomic_load_n(&v_graph.drain_until_us, __ATOMIC_ACQUIRE) > 1u) {
		v_graph.stop_left = zc_staged;
		v_graph.stop_tx = tx_cnt;
		v_graph.stop_done = __atomic_load_n(&venice_gpr_st.data_wr_done, __ATOMIC_ACQUIRE) - before_done;
		v_graph.stop_result = draining && !zc_staged && v_graph.stop_done == tx_cnt &&
		    !__atomic_load_n(&v_graph.sink_wr_err, __ATOMIC_ACQUIRE) &&
		    !glink.broken && !glink.given_up &&
		    __atomic_load_n(&venice_gpr_st.data_wr_err_cnt, __ATOMIC_ACQUIRE) == before_err_cnt;
	}
	__atomic_store_n(&v_pm_inflight, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&v_pm_zc_staged, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&v_graph.feeder_runs, false, __ATOMIC_RELEASE);
	thread_terminate(current_thread());
}

static void
venice_adsp_graph_stop(const struct hakios_board *board, bool quiesce)
{
	if (!__atomic_exchange_n(&v_graph.active, false, __ATOMIC_ACQ_REL) &&
	    !v_graph.opened && !v_graph.mem_mapped && !v_graph.smmu_on) {
		return;
	}
	if (!quiesce && hakios_audio_register_backend_ops != NULL) {
		(void)hakios_audio_register_backend_ops(NULL);
	}
	venice_adsp_tx_quiesce(quiesce);
	/* Freeze only the zero-copy path, for orderly shutdown with the
	 * protected route still up. Leave 40 ms of the original 200 ms
	 * join for the worker to retire. No secondary drain or new timeout. */
	const bool tail = !quiesce && v_graph.mi_wire == 4u && v_graph.sink_active &&
	    __atomic_load_n(&v_pm_standby, __ATOMIC_ACQUIRE) == 0u &&
	    __atomic_load_n(&v_pm_active_route, __ATOMIC_ACQUIRE) == HAKIOS_AUDIO_ROUTE_SPEAKER &&
	    v_graph.codec_ready && !v_graph.tone_mode && venice_tail_protected() &&
	    !__atomic_load_n(&v_graph.sink_head, __ATOMIC_ACQUIRE) &&
	    __atomic_load_n(&v_graph.feeder_runs, __ATOMIC_ACQUIRE) &&
	    __atomic_load_n(&v_graph.kicker_registered, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&v_graph.sink_wr_err, __ATOMIC_ACQUIRE);
	uint64_t stop_start = tail ? now_us() : 0u;
	__atomic_store_n(&v_graph.drain_until_us, tail ? stop_start + 160000u : 1u, __ATOMIC_RELEASE);
	__atomic_store_n(&v_graph.feeder_stop, true, __ATOMIC_RELEASE);
	/* Always keep the ring kicker registered until the single consumer worker
	 * has retired on orderly stop (prevents dual-consumer SPSC race with
	 * audio.c inline RING_KICK drain on non-tail stops too). */
	if (quiesce) {
		(void)__atomic_exchange_n(&v_graph.kicker_registered, false, __ATOMIC_ACQ_REL);
		(void)__atomic_exchange_n(&v_graph.sink_registered, false, __ATOMIC_ACQ_REL);
	}
	if (!quiesce) {
		thread_wakeup((event_t)&v_graph.sink_head);
		thread_wakeup((event_t)&venice_gpr_st.data_wr_done);
		for (uint32_t ms = 0u; ms < 200u && __atomic_load_n(&v_graph.feeder_runs, __ATOMIC_ACQUIRE); ms++) {
			thread_wakeup((event_t)&v_graph.sink_head);
			thread_wakeup((event_t)&venice_gpr_st.data_wr_done);
			sleep_ms(1);
		}
		bool done = !__atomic_load_n(&v_graph.feeder_runs, __ATOMIC_ACQUIRE);
		if (tail) {
			if (done) {
				tell("VENICE-ADSP-DRAIN: stage=%u left=%u posted=%u done=%u ok=%u us=%llu\n",
				    v_graph.stop_staged, v_graph.stop_left, v_graph.stop_tx, v_graph.stop_done,
				    v_graph.stop_result, (unsigned long long)(now_us() - stop_start));
			}
			__atomic_store_n(&v_graph.drain_until_us, 1u, __ATOMIC_RELEASE);
		}
		if (__atomic_exchange_n(&v_graph.sink_registered, false, __ATOMIC_ACQ_REL)) {
			hakios_audio_set_sink("nothing", NULL);
		}
		if (done && __atomic_exchange_n(&v_graph.kicker_registered, false, __ATOMIC_ACQ_REL) &&
		    hakios_audio_register_ring_kicker != NULL) {
			hakios_audio_register_ring_kicker(NULL);
		}
		if (!done) {
			/* A blocked thread may still hold the ring or DMA slice. */
			tell("VENICE-ADSP-SINK: stop timeout, retaining graph buffers\n");
			return;
		}
	}
	if (!quiesce) {
		venice_pm_lock_ensure();
		lck_mtx_lock(&pm_state_lock);
		__atomic_store_n(&v_pm_standby, 0u, __ATOMIC_RELEASE);
		if (v_graph.sink_active && v_graph.codec_ready) {
			venice_adsp_audible_dump_state("pre_stop");
		}
		venice_adsp_audible_cleanup(false);
		lck_mtx_unlock(&pm_state_lock);
	} else {
		__atomic_store_n(&v_pm_standby, 0u, __ATOMIC_RELEASE);
		venice_adsp_audible_cleanup(true);
	}

	uint32_t wait_ms = v_graph.wait_ms != 0u ? v_graph.wait_ms : 60u;
	if (!quiesce) {
		__atomic_store_n(&venice_gpr_st.data_wr_sink_live, false, __ATOMIC_RELEASE);
	}
	uint32_t stop_ok = 0u, stop_st = 0u, close_ok = 0u, close_st = 0u, unmap_ok = 0u, unmap_st = 0u;
	if (!quiesce && __atomic_load_n(&glink.channel[CHANNEL_GPR].open, __ATOMIC_ACQUIRE) && !glink.broken && !glink.given_up) {
		uint32_t rop = 0u;
		if (v_graph.started) {
			stop_ok = venice_graph_sg_cmd("stop", VENICE_APM_CMD_GRAPH_STOP, wait_ms, &rop, &stop_st) ? 1u : 0u;
			__atomic_store_n(&v_graph.started, false, __ATOMIC_RELEASE);
		}
		if (v_graph.opened) {
			close_ok = venice_graph_sg_cmd("close", VENICE_APM_CMD_GRAPH_CLOSE, wait_ms, &rop, &close_st) ? 1u : 0u;
			v_graph.opened = false;
		}
		if (v_graph.mem_mapped && v_graph.mem_map_handle != 0u) {
			unmap_ok = venice_graph_shmem_unmap("unmap", v_graph.mem_map_handle, wait_ms, &rop, &unmap_st) ? 1u : 0u;
			v_graph.mem_mapped = false;
			v_graph.mem_map_handle = 0u;
		}
	} else {
		__atomic_store_n(&v_graph.started, false, __ATOMIC_RELEASE);
		v_graph.opened = false;
		v_graph.mem_mapped = false;
	}
	venice_graph_smmu_restore(board, quiesce);
	if (!quiesce && v_graph.sink_active) {
		venice_wfm_emit_tl("stop");
		venice_pcm_audit_emit();
		if (v_graph.mi_wire >= 3u) {
			if (v_graph.amp_idle_count && v_graph.amp_idle[0].valid) {
				const struct venice_amp_quiet *q = &v_graph.quiet;
				for (uint32_t side = 0u; side < 2u; side++)
					venice_adsp_report_mode("drain", side, &q->mode[side]);
				tell("VENICE-ADSP-QUIET: tail=%u ge=(0x%x,0x%x) be=(0x%x,0x%x) ok=%u us=%u\n",
				    q->tail, q->global[0], q->global[1], q->block[0], q->block[1],
				    q->valid ? 1u : 0u, q->us);
			}
			for (uint32_t i = 0u; i < v_graph.amp_idle_count; i++) {
				const struct venice_amp_idle *a = &v_graph.amp_idle[i];
				tell("VENICE-ADSP-AMP-IDLE: n=%u f=%u peak=%u big=%u zd=%u irq2=(0x%x,0x%x) ok=%u us=%u\n",
				    i + 1u, a->frames, a->peak, a->big, a->zero_drops,
				    a->irq_top, a->irq_bottom, a->valid ? 1u : 0u, a->io_us);
				const struct venice_limit_meter *m = &a->meter;
				if (m->frames)
					tell("VENICE-ADSP-LIM-E: n=%u f=%u high=%u changed=%u max=%u tail=%u e=%llu/%llu\n",
					    i + 1u, m->frames, m->high, m->changed, m->largest, m->tail,
					    (unsigned long long)m->input_energy, (unsigned long long)m->error_energy);
			}
			tell("VENICE-ADSP-LIM: pre=%u post=%u new=%u period=%u max=%u/%u\n",
			    v_graph.pre_big, v_graph.post_big, v_graph.new_big, v_graph.period_big,
			    v_graph.pre_peak_step, v_graph.post_peak_step);
		}
		tell("VENICE-ADSP-CADENCE: wide=%llu n1024=%llu starts=%llu max_gap_lt100ms_us=%u short_nz=%llu\n",
		    (unsigned long long)v_graph.cadence.wide_chunks, (unsigned long long)v_graph.cadence.blocks1024,
		    (unsigned long long)v_graph.cadence.starts, v_graph.cadence.max_gap_us,
		    (unsigned long long)v_graph.sink_short_nonzero);
		tell("VENICE-ADSP-PERIODS: submitted=%llu partial=%llu padded=%llu frames_per_period=%u mid_pad=%llu eos_pad=%llu\n",
		    (unsigned long long)v_graph.sink_periods, (unsigned long long)v_graph.sink_short_periods,
		    (unsigned long long)v_graph.sink_padding, VENICE_SINK_PERIOD_FRAMES,
		    (unsigned long long)v_graph.sink_short_mid, (unsigned long long)v_graph.sink_short_eos);
		tell("VENICE-ADSP-SINK: in=%llu fed=%llu drop=%u wr_err=0x%x vol_gen=%u below=%u muted=%u codec_ok=%u zc_pull=%llu kicks=(%u,%u) short_nz=%llu mid_pad=%llu eos_pad=%llu lim=%llu\n",
		    (unsigned long long)__atomic_load_n(&v_graph.sink_frames_in, __ATOMIC_RELAXED),
		    (unsigned long long)__atomic_load_n(&v_graph.sink_frames_fed, __ATOMIC_RELAXED),
		    __atomic_load_n(&v_graph.sink_dropped, __ATOMIC_RELAXED),
		    __atomic_load_n(&v_graph.sink_wr_err, __ATOMIC_RELAXED),
		    v_graph.sink_vol_gen, v_graph.sink_vol_below, v_graph.sink_vol_muted ? 1u : 0u,
		    v_graph.codec_ready ? 1u : 0u,
		    (unsigned long long)__atomic_load_n(&v_graph.zc_pull_frames, __ATOMIC_RELAXED),
		    __atomic_load_n(&v_graph.zc_kicks_woken, __ATOMIC_RELAXED),
		    __atomic_load_n(&v_graph.zc_kicks_skipped, __ATOMIC_RELAXED),
		    (unsigned long long)v_graph.sink_short_nonzero,
		    (unsigned long long)v_graph.sink_short_mid,
		    (unsigned long long)v_graph.sink_short_eos,
		    (unsigned long long)v_graph.sink_lim_samples);
		if (__atomic_load_n(&venice_gpr_st.data_wr_dt_cnt, __ATOMIC_ACQUIRE) > 0u) {
			venice_graph_log_wdone_stat(0u);
		}
	}
	if (!quiesce && (stop_ok != 0u || close_ok != 0u || unmap_ok != 0u || v_graph.smmu_fsr != 0u || v_graph.smmu_sgfsr != 0u)) {
		tell("VENICE-ADSP-GRAPH-EXIT: stop=(%u,0x%x) close=(%u,0x%x) unmap=(%u,0x%x) fsr=(0x%x,0x%x)\n",
		    stop_ok, stop_st, close_ok, close_st, unmap_ok, unmap_st, v_graph.smmu_fsr, v_graph.smmu_sgfsr);
	}
	if (!quiesce) {
		int16_t *ring = __atomic_exchange_n(&v_graph.sink_ring, NULL, __ATOMIC_ACQ_REL);
		if (ring != NULL) {
			kmem_free(kernel_map, (vm_offset_t)ring,
			    (vm_size_t)VENICE_SINK_RING_FRAMES * HAKIOS_AUDIO_CHANNELS * sizeof(int16_t));
		}
		if (v_graph.buf_va != 0) {
			kmem_free(kernel_map, v_graph.buf_va, VENICE_GRAPH_BUF_BYTES);
			v_graph.buf_va = 0;
		}
		if (v_graph.tbl_va != 0) {
			kmem_free(kernel_map, v_graph.tbl_va, VENICE_GRAPH_TBL_BYTES);
			v_graph.tbl_va = 0;
		}
	}
}

static int16_t
venice_graph_sin_q16(uint32_t phase_q16)
{
	/* Quarter-wave LUT: sin(i * pi / 128) * 8192 for i = 0..64 (-12 dBFS, zero FP/SIMD) */
	static const int16_t qsin[65] = {
		   0,  201,  402,  603,  804, 1004, 1204, 1403,
		1602, 1799, 1995, 2190, 2384, 2576, 2767, 2956,
		3143, 3328, 3511, 3692, 3871, 4047, 4221, 4393,
		4561, 4727, 4890, 5050, 5207, 5360, 5510, 5657,
		5800, 5940, 6076, 6209, 6338, 6463, 6584, 6701,
		6814, 6923, 7028, 7129, 7225, 7317, 7405, 7488,
		7567, 7641, 7711, 7776, 7837, 7893, 7944, 7991,
		8033, 8070, 8102, 8130, 8153, 8171, 8184, 8192,
		8192
	};
	uint32_t idx = (phase_q16 >> 16) & 0xffu;
	uint32_t quad = idx >> 6;
	uint32_t pos = idx & 0x3fu;
	int16_t mag = (quad & 1u) == 0u ? qsin[pos] : qsin[64u - pos];
	return (quad >= 2u) ? (int16_t)(-mag) : mag;
}

static void
venice_graph_fill_chime(uint32_t slice_off, uint32_t hz, uint32_t *phase_q16, uint32_t graph_ch)
{
	int16_t *dst = (int16_t *)(v_graph.buf_va + slice_off);
	uint32_t ph_step = (uint32_t)(((uint64_t)hz << 24) / 48000ULL);
	uint32_t ph = *phase_q16;

	for (uint32_t i = 0u; i < 480u; i++) {
		int16_t s = venice_graph_sin_q16(ph);
		if (graph_ch == 1u) {
			dst[i] = s;
		} else {
			dst[i * 2u + 0u] = s;
			dst[i * 2u + 1u] = s;
		}
		ph = (ph + ph_step) & 0x00ffffffu;
	}
	*phase_q16 = ph;
}

static void
venice_graph_fill_frame(uint32_t slice_off, bool tone_sine, uint32_t graph_ch)
{
	/* 48-sample exact 1000 Hz cycle @ 48 kHz, amplitude 8192 (-12 dBFS), zero FP/SIMD */
	static const int16_t sin1k_48[48] = {
		    0,  1069,  2120,  3134,  4096,  4987,  5792,  6499,
		 7094,  7568,  7912,  8121,  8192,  8121,  7912,  7568,
		 7094,  6499,  5792,  4987,  4096,  3134,  2120,  1069,
		    0, -1069, -2120, -3134, -4096, -4987, -5792, -6499,
		-7094, -7568, -7912, -8121, -8192, -8121, -7912, -7568,
		-7094, -6499, -5792, -4987, -4096, -3134, -2120, -1069,
	};
	int16_t *dst = (int16_t *)(v_graph.buf_va + slice_off);
	uint32_t fbytes = (graph_ch == 1u) ? 960u : VENICE_GRAPH_FRAME_BYTES;
	if (!tone_sine) {
		bzero(dst, fbytes);
		return;
	}
	for (uint32_t i = 0u; i < 480u; i++) {
		int16_t s = sin1k_48[i % 48u];
		if (graph_ch == 1u) {
			dst[i] = s;
		} else {
			dst[i * 2u + 0u] = s;
			dst[i * 2u + 1u] = s;
		}
	}
}

static void
venice_graph_fill_stereo_test(uint32_t slice_off, uint32_t hz_l, uint32_t hz_r,
    uint32_t *phase_l_q16, uint32_t *phase_r_q16)
{
	int16_t *dst = (int16_t *)(v_graph.buf_va + slice_off);
	uint32_t step_l = (uint32_t)(((uint64_t)hz_l << 24) / 48000ULL);
	uint32_t step_r = (uint32_t)(((uint64_t)hz_r << 24) / 48000ULL);
	uint32_t pl = *phase_l_q16;
	uint32_t pr = *phase_r_q16;

	for (uint32_t i = 0u; i < 480u; i++) {
		dst[i * 2u + 0u] = venice_graph_sin_q16(pl);
		dst[i * 2u + 1u] = venice_graph_sin_q16(pr);
		pl = (pl + step_l) & 0x00ffffffu;
		pr = (pr + step_r) & 0x00ffffffu;
	}
	*phase_l_q16 = pl;
	*phase_r_q16 = pr;
}

static __attribute__((noinline, minsize)) void
venice_adsp_graph_run(const struct hakios_board *board, uint32_t graph_mode, uint32_t graph_keep,
    uint32_t sink_mode, bool apm_ready, bool prm_ready)
{
	uint8_t open_buf[768];
	uint8_t cfg_buf[VENICE_GRAPH_CFG_CAP];
	uint32_t wait_ms = 500u, smmu_mode = 0u, nframes = 2u, oob_mode = 1u;
	uint32_t tone_mode = 0u, tone_ms = 1000u, lpi_mux = 1u, do_codec = 1u, sink_unmute = 1u, limiter_en = 1u;
	uint32_t stereo_mode = 1u, qaif_slots = 4u, hw_ch = 1u, graph_ch = 0u, b11_ch2 = 0u, b11_w4 = 2u;
	uint32_t cs_selftest = 0u, cs_slot_scan = 0u;
	uint32_t preroll_frames = VENICE_SINK_PREROLL_FRAMES;
	uint32_t open_ok = 0u, open_op = 0u, open_st = 0u;
	uint32_t cfg_ok = 0u, cfg_op = 0u, cfg_st = 0u;
	uint32_t prep_ok = 0u, prep_op = 0u, prep_st = 0u;
	uint32_t start_ok = 0u, start_op = 0u, start_st = 0u;
	uint32_t map_ok = 0u, map_op = 0u, map_st = 0u, map_hdl = 0u;
	uint32_t mf_ok = 0u, mf_op = 0u, mf_st = 0u;
	uint32_t wr_ok_cnt = 0u, wr_last_st = 0u;
	__atomic_store_n(&venice_gpr_st.data_wr_sink_live, false, __ATOMIC_RELEASE);
	uint32_t stop_ok = 0u, stop_st = 0u, close_ok = 0u, close_st = 0u, unmap_ok = 0u, unmap_st = 0u;

	if (graph_mode == 0u) {
		return;
	}
	PE_parse_boot_argn("adsp_graph_ms", &wait_ms, sizeof(wait_ms));
	PE_parse_boot_argn("adsp_graph_smmu", &smmu_mode, sizeof(smmu_mode));
	PE_parse_boot_argn("adsp_graph_frames", &nframes, sizeof(nframes));
	PE_parse_boot_argn("adsp_graph_oob", &oob_mode, sizeof(oob_mode));
	PE_parse_boot_argn("adsp_tone", &tone_mode, sizeof(tone_mode));
	PE_parse_boot_argn("adsp_tone_ms", &tone_ms, sizeof(tone_ms));
	PE_parse_boot_argn("adsp_cs_selftest", &cs_selftest, sizeof(cs_selftest));
	PE_parse_boot_argn("adsp_cs_slot_scan", &cs_slot_scan, sizeof(cs_slot_scan));
	if (cs_selftest != 0u && tone_mode == 0u) {
		tone_mode = 1u; /* hardware-safe 1 kHz -12 dBFS AC sine via ADSP (zero DC) */
		if (tone_ms < 1200u) tone_ms = 1200u;
	}
	PE_parse_boot_argn("adsp_lpi_mux", &lpi_mux, sizeof(lpi_mux));
	PE_parse_boot_argn("adsp_codec", &do_codec, sizeof(do_codec));
	PE_parse_boot_argn("adsp_limiter", &limiter_en, sizeof(limiter_en));
	sink_unmute = (do_codec != 0u) ? 1u : 0u;
	PE_parse_boot_argn("adsp_sink_unmute", &sink_unmute, sizeof(sink_unmute));
	PE_parse_boot_argn("adsp_stereo", &stereo_mode, sizeof(stereo_mode));
	if (stereo_mode != 0u) {
		/* Default dual-CS35L43 stereo (top 0x40=ASPRX1/L, bot 0x41=ASPRX2/R).
		 * Verified live in r1083 (v289) with corrected 0x08001b11
		 * (active_slot_mask=0x3, intf_idx=1, cdo=1, fs_src=1).
		 * Boot-arg adsp_stereo=0 remains the mono escape hatch. */
		hw_ch = 2u;
		b11_ch2 = 1u;
	}
	PE_parse_boot_argn("adsp_qaif_slots", &qaif_slots, sizeof(qaif_slots));
	if (qaif_slots != 2u && qaif_slots != 4u) qaif_slots = 4u;
	PE_parse_boot_argn("adsp_hw_ch", &hw_ch, sizeof(hw_ch));
	if (hw_ch != 1u && hw_ch != 2u) hw_ch = 1u;
	graph_ch = hw_ch;
	PE_parse_boot_argn("adsp_graph_ch", &graph_ch, sizeof(graph_ch));
	if (graph_ch != 1u && graph_ch != 2u) graph_ch = hw_ch;
	PE_parse_boot_argn("adsp_b11_ch2", &b11_ch2, sizeof(b11_ch2));
	PE_parse_boot_argn("adsp_b11_w4", &b11_w4, sizeof(b11_w4));
	const uint32_t mi_wire = venice_graph_mi_requested();
	if (mi_wire) {
		/* Matched RX profiles, including the PRM clock requested in adsp.c.
		 * Never run the configurable tone/slot probes on this path. */
		uint32_t held = __atomic_load_n(&venice_gpr_st.prm_clk_hz_held, __ATOMIC_ACQUIRE);
		if (held != VENICE_MI_BCLK_HZ || stereo_mode > 1u || (mi_wire != 2u && stereo_mode != 1u) ||
		    tone_mode || cs_slot_scan || (mi_wire == 4u && !limiter_en)) {
			tell("VENICE-ADSP-MI: blocked clk=%u stereo=%u tone=%u scan=%u\n", held, stereo_mode, tone_mode, cs_slot_scan);
			return;
		}
		/* Both Xiaomi RX profiles use two physical slots, but 0x49f8
		 * carries one S32 channel. Drive ASPRX1 on both amplifiers. */
		qaif_slots = b11_w4 = 2u;
		stereo_mode = mi_wire != 2u;
		hw_ch = graph_ch = stereo_mode ? 2u : 1u;
		b11_ch2 = stereo_mode;
	}
	PE_parse_boot_argn("adsp_prl", &preroll_frames, sizeof(preroll_frames));
	preroll_frames = venice_clamp_preroll_frames(preroll_frames);
	uint32_t frame_bytes = (graph_ch == 1u) ? 960u : VENICE_GRAPH_FRAME_BYTES;
	if (wait_ms < 10u) wait_ms = 10u;
	if (wait_ms > 5000u) wait_ms = 5000u;
	if (nframes < 1u) nframes = 1u;
	if (nframes > 4u) nframes = 4u;
	if (tone_ms < 100u) tone_ms = 100u;
	if (tone_ms > 10000u) tone_ms = 10000u;

	if (!apm_ready || !prm_ready) {
		tell("VENICE-ADSP-GRAPH: skipped(apm=%u prm=%u)\n", apm_ready ? 1u : 0u, prm_ready ? 1u : 0u);
		return;
	}

	bzero(&v_graph, sizeof(v_graph));
	v_graph.active = true;
	v_graph.mi_wire = mi_wire;
	v_graph.wait_ms = wait_ms;
	v_graph.graph_ch = graph_ch;
	v_graph.hw_ch = hw_ch;
	v_graph.qaif_slots = qaif_slots;
	v_graph.frame_bytes = frame_bytes;
	v_graph.stereo_mode = stereo_mode;
	v_graph.sink_unmute = sink_unmute;
	v_graph.tone_mode = tone_mode;
	v_graph.limiter_en = (limiter_en != 0u) ? 1u : 0u;
	v_graph.preroll_frames = preroll_frames;
	bool audible_req = (tone_mode != 0u || (sink_mode != 0u && sink_unmute != 0u));
	venice_adsp_set_audible_allowed(audible_req);
	__atomic_store_n(&venice_gpr_st.graph_evt_cnt, 0u, __ATOMIC_RELEASE);
	venice_gpr_st.graph_evt_op = 0u;
	venice_gpr_st.graph_evt_tok = 0u;
	venice_gpr_st.graph_evt_len = 0u;
	bzero(venice_gpr_st.graph_evt_w, sizeof(venice_gpr_st.graph_evt_w));
	__atomic_store_n(&venice_gpr_st.data_wr_done, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.data_wr_tx_cnt, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.data_wr_err, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.data_wr_err_cnt, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.data_wr_first_err, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.data_wr_raw_last_us, 0ULL, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.data_wr_last_us, 0ULL, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.data_wr_dt_cnt, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.data_wr_active_dt_cnt, 0u, __ATOMIC_RELEASE);
	venice_gpr_st.data_wr_dt_min_us = 0u;
	venice_gpr_st.data_wr_dt_max_us = 0u;
	venice_gpr_st.data_wr_active_max_us = 0u;
	venice_gpr_st.data_wr_dt_sum_us = 0ULL;
	bzero(venice_gpr_st.data_wr_first_dt_us, sizeof(venice_gpr_st.data_wr_first_dt_us));
	__atomic_store_n(&venice_gpr_st.data_mf_done, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_gpr_st.data_mf_err, 0u, __ATOMIC_RELEASE);

	tell("VENICE-ADSP-GTRACE: step=begin apm=%u prm=%u smmu=%u oob=%u wait_ms=%u core=%u ac=%u clk=0x%x\n",
	    apm_ready ? 1u : 0u, prm_ready ? 1u : 0u, smmu_mode, oob_mode, wait_ms,
	    __atomic_load_n(&venice_gpr_st.prm_core_held, __ATOMIC_ACQUIRE) ? 1u : 0u,
	    __atomic_load_n(&venice_gpr_st.prm_ac_held, __ATOMIC_ACQUIRE) ? 1u : 0u,
	    __atomic_load_n(&venice_gpr_st.prm_clk_id_held, __ATOMIC_ACQUIRE));

	uint32_t max_intent = venice_graph_dump_intents();
	v_graph.max_intent = max_intent;

	bool smmu_ok = venice_graph_smmu_setup(board, smmu_mode);
	if (!smmu_ok) {
		tell("VENICE-ADSP-GRAPH: smmu_setup=0\n");
		venice_adsp_graph_stop(board, false);
		return;
	}

	/* 1. SHARED_MEM_MAP_REGIONS FIRST (44 B) so GRAPH_OPEN/SET_CFG can go out-of-band (40 B) */
	map_ok = venice_graph_shmem_map("map", v_graph.dsp_addr, VENICE_GRAPH_BUF_BYTES,
	    wait_ms, &map_op, &map_st, &map_hdl) ? 1u : 0u;
	if (map_ok != 0u && map_hdl != 0u) {
		v_graph.mem_mapped = true;
		v_graph.mem_map_handle = map_hdl;
	}

	/* Mux LPI I2S1 pins (gpio10,11,15,16) BEFORE GRAPH_PREPARE/START, matching machine_dlkm.ko
	 * msm_common_snd_startup() ordering (0xd74). Strictly gated off when unmute=0 && tone=0. */
	if (audible_req) {
		venice_adsp_lpi_mux_apply(lpi_mux);
	}

	/* 2. APM_CMD_GRAPH_OPEN (OOB 40 B if mapped and oob_mode!=0 or > max_intent) */
	uint32_t open_len = venice_graph_build_open(open_buf, sizeof(open_buf));
	if (open_len != 0u && (v_graph.mem_mapped || oob_mode == 0u ||
	    (max_intent != 0u && open_len + 24u <= max_intent))) {
		open_ok = venice_graph_send_apm_cmd("open", VENICE_APM_CMD_GRAPH_OPEN,
		    open_buf, open_len, VENICE_GRAPH_OOB_OPEN_OFF, oob_mode, max_intent,
		    wait_ms, &open_op, &open_st, NULL) ? 1u : 0u;
		if (open_ok != 0u && open_st == 0u) {
			v_graph.opened = true;
		}
	}

	/* 3. APM_CMD_SET_CFG + APM_CMD_GRAPH_PREPARE */
	if (v_graph.opened) {
		uint32_t cfg_len = venice_graph_build_set_cfg(cfg_buf, sizeof(cfg_buf), qaif_slots, hw_ch, b11_ch2, b11_w4);
		if (cfg_len != 0u) {
			venice_graph_dump_cfg_full(cfg_buf + 16u, cfg_len - 16u, qaif_slots, hw_ch, graph_ch, frame_bytes);
			cfg_ok = venice_graph_send_apm_cmd("cfg", VENICE_APM_CMD_SET_CFG,
			    cfg_buf, cfg_len, VENICE_GRAPH_OOB_CFG_OFF, oob_mode, max_intent,
			    wait_ms, &cfg_op, &cfg_st, NULL) ? 1u : 0u;
			if (cfg_ok == 0u || cfg_st != 0u) {
				if (venice_graph_send_cfg_split(cfg_buf, cfg_len, oob_mode, max_intent, wait_ms)) {
					cfg_ok = 1u;
					cfg_st = 0u;
				}
			}
		}
		if (mi_wire) {
			tell("VENICE-ADSP-MI: mfc=0x%x q=0x%x pcm=16 mfc_out=32 slot=32 wl=%u cfg=(%u,0x%x)\n",
			    venice_graph_mfc_iid(), venice_graph_qaif_iid(), mi_wire == 4u ? 32u : 24u, cfg_ok, cfg_st);
		}
		/* A partially configured converter must never drive the speakers. */
		if (!mi_wire || (cfg_ok && cfg_st == 0u)) {
			prep_ok = venice_graph_sg_cmd("prep", VENICE_APM_CMD_GRAPH_PREPARE, wait_ms, &prep_op, &prep_st) ? 1u : 0u;
		}
	}

	/* 4. APM_CMD_GRAPH_START */
	if (v_graph.opened && prep_ok != 0u && prep_st == 0u) {
		v_graph.prepared = true;
		start_ok = venice_graph_sg_cmd("start", VENICE_APM_CMD_GRAPH_START, wait_ms, &start_op, &start_st) ? 1u : 0u;
		if (start_ok != 0u && start_st == 0u) {
			__atomic_store_n(&v_graph.started, true, __ATOMIC_RELEASE);
		}
	}

	/* 5. WR_SH_MEM_EP_MEDIA_FORMAT + PCM frames (and optional audible 1 kHz / 4-note chime / sink unmute) */
	bool tone_codec_ok = false;
	if (__atomic_load_n(&v_graph.started, __ATOMIC_ACQUIRE) && v_graph.mem_mapped) {
		mf_ok = venice_graph_send_media_fmt(graph_ch, wait_ms, &mf_op, &mf_st) ? 1u : 0u;
		if (mf_ok != 0u && mf_st == 0u) {
			static const uint32_t chime_hz[4] = { 440u, 554u, 659u, 880u };
			uint32_t phase_q16 = 0u, phase_r_q16 = 0u;
			uint32_t total_frames = (tone_mode != 0u) ? (tone_ms / 10u) : nframes;
			if (total_frames < nframes) total_frames = nframes;
			if (audible_req) {
				v_graph.unmute_calls++;
				tone_codec_ok = venice_adsp_audible_prepare(lpi_mux, stereo_mode);
				v_graph.codec_ready = tone_codec_ok;
			}
			for (uint32_t i = 0u; i < nframes; i++) {
				uint32_t st = 0u, wr_seq = 0u, wr_ms = 0u;
				int wr_rc = 0;
				uint32_t slice_off = (i & VENICE_GRAPH_PCM_MASK) * 4096u;
				if (stereo_mode >= 2u && graph_ch == 2u) {
					venice_graph_fill_stereo_test(slice_off, 440u, 880u, &phase_q16, &phase_r_q16);
				} else if (tone_mode >= 2u) {
					uint32_t q = (i * 4u) / total_frames;
					venice_graph_fill_chime(slice_off, chime_hz[q & 3u], &phase_q16, graph_ch);
				} else {
					/* All priming frames are silence unless an explicit tone was requested. */
					venice_graph_fill_frame(slice_off, tone_mode != 0u, graph_ch);
				}
				if (venice_graph_send_wr_buf_ex(slice_off, frame_bytes, wait_ms, &st, true,
				    i == 0u && tone_codec_ok, &wr_seq, &wr_rc, &wr_ms) && st == 0u) {
					wr_ok_cnt++;
				} else {
					wr_last_st = st != 0u ? st : 0xffu;
					venice_graph_log_evt("wr");
					venice_graph_emit_wr_fail_tl(i, wr_seq, wr_rc, st, wr_ms);
					break;
				}
			}
			if (tone_codec_ok) {
				venice_adsp_audible_dump_state("post_wr");
			}
			if (tone_mode != 0u && wr_ok_cnt == nframes) {
				uint32_t tone_ok = wr_ok_cnt, tone_err = 0u;
				uint64_t t_tone0 = now_us();
				uint32_t before_done = __atomic_load_n(&venice_gpr_st.data_wr_done, __ATOMIC_ACQUIRE);
				uint32_t before_err_cnt = __atomic_load_n(&venice_gpr_st.data_wr_err_cnt, __ATOMIC_ACQUIRE);
				uint32_t tx_cnt = 0u, pipe_done = 0u, cur_scan_slot = 0xffffffffu;

				for (uint32_t fi = nframes; fi < total_frames && !glink.broken && !glink.given_up; fi++) {
					if (!venice_graph_wr_wait(before_done, before_err_cnt, tx_cnt, 1u, wait_ms, &pipe_done, &tone_err)) {
						wr_last_st = tone_err;
						break;
					}
					if (cs_slot_scan != 0u && tone_codec_ok) {
						uint32_t want_slot = ((fi * 4u) / total_frames) & 3u;
						if (want_slot != cur_scan_slot) {
							cur_scan_slot = want_slot;
							venice_adsp_audible_set_rx_slot(want_slot);
							tell("VENICE-ADSP-SLOT-SCAN: slot=%u fi=%u/%u\n", want_slot, fi, total_frames);
						}
					}
					uint32_t slice_off = (fi & VENICE_GRAPH_PCM_MASK) * 4096u;
					if (stereo_mode >= 2u && graph_ch == 2u) {
						venice_graph_fill_stereo_test(slice_off, 440u, 880u, &phase_q16, &phase_r_q16);
					} else if (tone_mode >= 2u) {
						uint32_t q = (fi * 4u) / total_frames;
						venice_graph_fill_chime(slice_off, chime_hz[q & 3u], &phase_q16, graph_ch);
					} else {
						venice_graph_fill_frame(slice_off, true, graph_ch);
					}
					if (!venice_graph_wr_post(slice_off, frame_bytes, NULL)) {
						tone_err = 0xfeu;
						wr_last_st = tone_err;
						break;
					}
					tx_cnt++;
				}
				if (tone_err == 0u && tx_cnt > 0u) {
					if (!venice_graph_wr_wait(before_done, before_err_cnt, tx_cnt, 0u, wait_ms, &pipe_done, &tone_err)) {
						wr_last_st = tone_err;
					}
				}
				if (tone_err != 0u) {
					venice_graph_log_evt("tone");
				}
				tone_ok += pipe_done;
				wr_ok_cnt += pipe_done;
				uint32_t elapsed_ms = (uint32_t)((now_us() - t_tone0) / 1000ULL);
				tell("VENICE-ADSP-TONE: hz=%s ms=%u frames=%u ok=%u err=0x%x elapsed_ms=%u codec_ok=%u\n",
				    tone_mode >= 2u ? "chime" : "1000", tone_ms, total_frames, tone_ok, tone_err,
				    elapsed_ms, tone_codec_ok ? 1u : 0u);
				venice_graph_log_wdone_stat(elapsed_ms);
			}
		} else {
			venice_graph_log_evt("mf");
		}
	}

	bool sink_ready = sink_mode != 0u && mf_ok != 0u && mf_st == 0u &&
	    wr_ok_cnt >= nframes && wr_last_st == 0u && (sink_unmute == 0u || v_graph.codec_ready);
	bool keep_now = (graph_keep != 0u || sink_ready) && v_graph.mem_mapped && __atomic_load_n(&v_graph.started, __ATOMIC_ACQUIRE);
	if (!keep_now) {
		venice_adsp_audible_cleanup(false);
	}
	bool smmu_was_on = v_graph.smmu_on;
	if (keep_now && sink_ready) {
		vm_size_t rbytes = (vm_size_t)VENICE_SINK_RING_FRAMES * HAKIOS_AUDIO_CHANNELS * sizeof(int16_t);
		vm_offset_t ring_va = 0;
		/* Clear boot-probe WDONE timestamps before live sink playback begins */
		venice_graph_reset_wdone_stats();
		venice_wfm_reset(now_us());
		venice_pcm_audit_reset(&v_graph.pcm_audit);
		if (kmem_alloc(kernel_map, &ring_va, rbytes,
		    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) == KERN_SUCCESS) {
			thread_t fth = NULL;
			__atomic_store_n(&v_graph.sink_ring, (int16_t *)ring_va, __ATOMIC_RELEASE);
			v_graph.sink_active = true;
			v_graph.feeder_stop = false;
			__atomic_store_n(&venice_gpr_st.data_wr_sink_live, true, __ATOMIC_RELEASE);
			__atomic_store_n(&v_graph.feeder_runs, true, __ATOMIC_RELEASE);
			uint32_t feeder_prio = VENICE_ADSP_MAXPRI_KERNEL;
			uint32_t prio_rt = 1u;
			PE_parse_boot_argn("adsp_feeder_prio", &feeder_prio, sizeof(feeder_prio));
			if (feeder_prio < VENICE_ADSP_BASEPRI_KERNEL) feeder_prio = VENICE_ADSP_BASEPRI_KERNEL;
			if (feeder_prio > VENICE_ADSP_MAXPRI_KERNEL) feeder_prio = VENICE_ADSP_MAXPRI_KERNEL;
			PE_parse_boot_argn("adsp_prio_rt", &prio_rt, sizeof(prio_rt));
			v_adsp_irq.feeder_prio = feeder_prio;
			v_adsp_irq.feeder_rt_ok = 0u;
			if (kernel_thread_start_priority(venice_adsp_sink_feeder, NULL, (integer_t)feeder_prio, &fth) == KERN_SUCCESS) {
				if (prio_rt != 0u &&
				    venice_adsp_apply_rt_policy(fth, 10000000ULL, 1000000ULL, 2000000ULL)) {
					v_adsp_irq.feeder_rt_ok = 1u;
				}
				thread_deallocate(fth);
				if (hakios_audio_register_ring_kicker != NULL) {
					hakios_audio_register_ring_kicker(venice_adsp_ring_kick);
					__atomic_store_n(&v_graph.kicker_registered, true, __ATOMIC_RELEASE);
				}
				hakios_audio_set_sink("venice-adsp", venice_adsp_audio_sink);
				__atomic_store_n(&v_graph.sink_registered, true, __ATOMIC_RELEASE);
				if (hakios_audio_get_route != NULL) {
					__atomic_store_n(&v_pm_active_route, hakios_audio_get_route(), __ATOMIC_RELEASE);
				}
				if (hakios_audio_register_backend_ops != NULL) {
					(void)hakios_audio_register_backend_ops(&venice_adsp_pm_ops);
				}
				venice_adsp_tx_init_if_enabled();
				if (__atomic_load_n(&v_graph.sink_wr_err, __ATOMIC_ACQUIRE) ||
				    __atomic_load_n(&v_graph.feeder_stop, __ATOMIC_ACQUIRE)) {
					if (hakios_audio_register_backend_ops != NULL) {
						(void)hakios_audio_register_backend_ops(NULL);
					}
					__atomic_store_n(&venice_gpr_st.data_wr_sink_live, false, __ATOMIC_RELEASE);
					if (__atomic_exchange_n(&v_graph.kicker_registered, false, __ATOMIC_ACQ_REL) &&
					    hakios_audio_register_ring_kicker != NULL) {
						hakios_audio_register_ring_kicker(NULL);
					}
					if (__atomic_exchange_n(&v_graph.sink_registered, false, __ATOMIC_ACQ_REL)) {
						hakios_audio_set_sink("nothing", NULL);
					}
				} else {
					tell("VENICE-ADSP-SINK: ready ring=%u period=%u codec_ok=%u unmute=%u slots=%u ch=%u v=60 stereo=%u shm_slots=%u inflight=%u preroll=%u partial_us=%u lim=%u prio=%u rt=%u ipcc_irq=%u\n",
					    VENICE_SINK_RING_FRAMES, VENICE_SINK_PERIOD_FRAMES,
					    v_graph.codec_ready ? 1u : 0u, sink_unmute, qaif_slots, graph_ch,
					    (graph_ch == 2u && hw_ch == 2u && b11_ch2 != 0u) ? 1u : 0u,
					    VENICE_GRAPH_PCM_SLOTS, VENICE_GRAPH_MAX_INFLIGHT,
					    v_graph.preroll_frames, VENICE_ZC_PARTIAL_TIMEOUT_US,
					    v_graph.limiter_en, v_adsp_irq.feeder_prio, v_adsp_irq.feeder_rt_ok,
					    v_adsp_irq.attached ? 1u : 0u);
				}
			} else {
				__atomic_store_n(&venice_gpr_st.data_wr_sink_live, false, __ATOMIC_RELEASE);
				v_graph.sink_active = false;
				__atomic_store_n(&v_graph.feeder_runs, false, __ATOMIC_RELEASE);
				__atomic_store_n(&v_graph.sink_ring, NULL, __ATOMIC_RELEASE);
				kmem_free(kernel_map, ring_va, rbytes);
			}
		}
		if (!__atomic_load_n(&v_graph.sink_registered, __ATOMIC_ACQUIRE) && !v_graph.sink_active &&
		    graph_keep == 0u) {
			tell("VENICE-ADSP-SINK: unavailable, releasing graph\n");
			venice_adsp_audible_cleanup(false);
			keep_now = false;
		}
	}

	if (!keep_now) {
		venice_adsp_set_audible_allowed(false);
		uint32_t rop = 0u;
		if (__atomic_load_n(&v_graph.started, __ATOMIC_ACQUIRE)) {
			stop_ok = venice_graph_sg_cmd("stop", VENICE_APM_CMD_GRAPH_STOP, wait_ms, &rop, &stop_st) ? 1u : 0u;
			__atomic_store_n(&v_graph.started, false, __ATOMIC_RELEASE);
		}
		if (v_graph.opened) {
			close_ok = venice_graph_sg_cmd("close", VENICE_APM_CMD_GRAPH_CLOSE, wait_ms, &rop, &close_st) ? 1u : 0u;
			v_graph.opened = false;
		}
		if (v_graph.mem_mapped && v_graph.mem_map_handle != 0u) {
			unmap_ok = venice_graph_shmem_unmap("unmap", v_graph.mem_map_handle, wait_ms, &rop, &unmap_st) ? 1u : 0u;
			v_graph.mem_mapped = false;
			v_graph.mem_map_handle = 0u;
		}
		venice_graph_smmu_restore(board, false);
		__atomic_store_n(&v_graph.active, false, __ATOMIC_RELEASE);
		if (v_graph.buf_va != 0) {
			kmem_free(kernel_map, v_graph.buf_va, VENICE_GRAPH_BUF_BYTES);
			v_graph.buf_va = 0;
		}
		if (v_graph.tbl_va != 0) {
			kmem_free(kernel_map, v_graph.tbl_va, VENICE_GRAPH_TBL_BYTES);
			v_graph.tbl_va = 0;
		}
	}

	tell("VENICE-ADSP-GRAPH: open=(%u,0x%x) cfg=(%u,0x%x) prep=(%u,0x%x) start=(%u,0x%x) map=(%u,0x%x,0x%x) wr=(%u/%u,mf=%u/0x%x,st=0x%x)\n",
	    open_ok, open_st, cfg_ok, cfg_st, prep_ok, prep_st, start_ok, start_st,
	    map_ok, map_st, map_hdl, wr_ok_cnt,
	    (tone_mode != 0u && mf_ok != 0u && mf_st == 0u) ? (tone_ms / 10u) : nframes,
	    mf_ok, mf_st, wr_last_st);
	tell("VENICE-ADSP-GRAPH2: keep=%u sink=%u smmu=(on=%u,pass=%u,skip=%u,cb=%u,fsr=0x%x/0x%x,pa=0x%llx) stop=(%u,0x%x) close=(%u,0x%x) unmap=(%u,0x%x)\n",
	    keep_now ? 1u : 0u, v_graph.sink_registered ? 1u : 0u,
	    smmu_was_on ? 1u : 0u, v_graph.smmu_passed ? 1u : 0u, v_graph.smmu_skipped ? 1u : 0u,
	    v_graph.smmu_ctx, v_graph.smmu_fsr, v_graph.smmu_sgfsr, (unsigned long long)v_graph.dsp_addr,
	    stop_ok, stop_st, close_ok, close_st, unmap_ok, unmap_st);
}

#endif /* VENICE_ADSP_GRAPH_H */
