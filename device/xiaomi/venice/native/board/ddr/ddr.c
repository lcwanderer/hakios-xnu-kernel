/* SPDX-License-Identifier: APSL-2.0 */
/*
 * The memory's bandwidth, asked of RPMh: the feature "ddr-rpmh".
 *
 * The boot loader leaves the memory's bus clock at a modest rate; a system that wants more votes for
 * it on the memory's bus clock managers ("BCM"), through its RPMh sequencer. Where the command
 * database and the sequencer are comes from the SoC file's rpmh { } (board/board.h).
 *
 *   ddr=0      (the default on venice/SM8950) strictly no-op
 *   ddr=1      what the command database has for the memory, and what the sequencer's slots hold: read only
 *              (overrides with_cpufreq when explicitly passed)
 *   ddr=2      (the default on non-venice with cpufreq=1; explicit on venice) vote for the most on MC0, SH0, ACV
 *   ddr_fp=1   (with ddr=2) also vote on SM8950 dcvs_fp BCMs MC4 and SH4 when present in cmd_db
 *   ddr_dyn=1  (default 1 when dv=1 or dv=2 on SM8950; ddr_dyn=0 for static vote rollback) proportional DDR/LLCC
 *              co-scaling across MC0/SH0/MC4/SH4 using SM8950 dcvs_fp.ko + qcom_memlat OPP tables.
 *
 * SM8950 apps_rsc_drv2 (vendor_boot-0-merged.dts: rsc@18900000 drv-2=0x18920000, tcs-offset=0xd00,
 * tcs-distance=0x2a0, tcs-config=<2 3 0 2 1 2 3 0 4 1>): 3 active, 2 sleep, 2 wake, 1 control = 8 TCSs.
 * Register layout (v2 vs v3) is selected from RSC_DRV_ID, verified against SM8950 qcom_rpmh.ko.
 *
 * Layouts: Linux drivers/soc/qcom/cmd-db.c, rpmh-rsc.c, drivers/interconnect/qcom/bcm-voter.c, dcvs_fp.ko.
 */
#include <kern/clock.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include "venice_desktop_defaults.h"
#include <sys/board/input.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include "venice_ddr_cooperate.h"

#include "kernel.h"
#include "board.h"
#include "cmd_db.h"
#include "log.h"
#define HAKIOS_MMIO_SYNC
#include "mmio.h"
#include "rpmh.h"

/*
 * The loader's log as well: this runs early, and the kernel's own log of a run keeps only its end. With
 * interrupts off -- on the way back to the loader (hakios_ddr_quiesce()) -- the loader's log only: the
 * kernel's console may not be written there, and printf was a panic ("Console I/O from interrupt-disabled
 * context") at the end of every run once the memory vote was taken away on the way back.
 */
#define tell hakios_say

extern void hakios_cpufreq_quiesce(void);      /* board/cpufreq.c */

/*
 * Boot-arg ddr=1: the memory's bus clock managers ("BCM") in the command database the boot loader
 * left, with what is needed to vote for bandwidth on them -- only read.
 */
#define CMD_DB_SIZE             (hakios_board()->rpmh.cmd_db_size)      /* where it is: the SoC file's rpmh { } */
struct cmd_db_bcm {                             /* a BCM's auxiliary data (Linux: struct bcm_db) */
	uint32_t unit;
	uint16_t width;
	uint8_t vcd, reserved;
};

static bool
ddr_is_sm8950(void)
{
	const struct hakios_board *b = hakios_board();

	return b != NULL && b->soc != NULL && strcmp(b->soc, "sm8950") == 0;
}

static bool
ddr_is_venice(void)
{
	const struct hakios_board *b = hakios_board();

	return b != NULL && b->name != NULL && strcmp(b->name, "venice") == 0;
}

static const char *
ddr_tcs_label(bool is_sm8950, unsigned t)
{
	if (is_sm8950) {
		/* qcom,tcs-config = <2 3 0 2 1 2 3 0 4 1>: 3 active, 2 sleep, 2 wake, 1 control */
		return t < 3 ? "active" : t < 5 ? "sleep" : t < 7 ? "wake" : "control";
	}
	return t < 2 ? "active" : t < 5 ? "sleep" : t < 8 ? "wake" : "control";
}

static void
ddr_look(void)
{
	/* (memory, not registers: mapped so that reads of any size and alignment are allowed) */
	const struct cmd_db_header *db = (const struct cmd_db_header *)ml_io_map_wcomb(hakios_board()->rpmh.cmd_db, CMD_DB_SIZE);

	if (db == NULL || !hakios_cmd_db_valid(db)) {
		tell("ddr: no command database\n");
		return;
	}
	tell("ddr: cmd_db at %#x ver=%#x size=%#x\n", hakios_board()->rpmh.cmd_db, db->version, CMD_DB_SIZE);
	for (unsigned s = 0; s < CMD_DB_SLAVES; s++) {
		const struct cmd_db_entry *entry;

		if (db->slave[s].id != CMD_DB_BCM) {
			continue;
		}
		tell("ddr: cmd_db BCM slave %u: %u entries\n", s, db->slave[s].count);
		for (unsigned i = 0; (entry = hakios_cmd_db_entry(db, CMD_DB_SIZE, s, i)) != NULL; i++) {
			struct cmd_db_bcm aux = { 0 };
			char name[9] = { 0 };
			unsigned length;
			const uint8_t *data = hakios_cmd_db_data(db, CMD_DB_SIZE, s, entry, &length);

			memcpy(name, entry->id, 8);
			if (data != NULL && length >= sizeof(aux)) {
				memcpy(&aux, data, sizeof(aux));
			}
			tell("ddr: BCM %-8s at %#x: unit %u, width %u, vcd %u (aux %u bytes)\n", name, entry->address, aux.unit,
			    aux.width, aux.vcd, entry->length);
		}
	}
}

/*
 * ... and what the boot loader's firmware left in the application processor's RPMh command slots
 * ("DRV 2"; Linux: rpmh-rsc.c): on SM8950, 3 active, 2 sleep, 2 wake and 1 control (8 total); on
 * sc7280-family SoCs, 2 active, 3 sleep, 3 wake and 1 control (9 total). Uses RSC_DRV_ID major
 * version to pick v2 vs v3 slot register offsets (matching hakios_rpmh_send_rsc()).
 */
#define RSC_SIZE                0x10000UL       /* where it is: the SoC file's rpmh { } */
#define RSC_TCS_STRIDE          0x2a0U
#define RSC_TCS(n, reg)         (hakios_board()->rpmh.tcs_offset + RSC_TCS_STRIDE * (n) + (reg))
#define RSC_DRV_CONFIG          0x0cU
#define RSC_TCS_COUNT_DEFAULT   9U
#define RSC_TCS_COUNT_SM8950    8U
#define RSC_CMDS                16U

static void
ddr_slots(void)
{
	vm_offset_t rsc = ml_io_map(hakios_board()->rpmh.rsc, RSC_SIZE);
	bool is_sm8950 = ddr_is_sm8950();
	unsigned tcs_count = is_sm8950 ? RSC_TCS_COUNT_SM8950 : RSC_TCS_COUNT_DEFAULT;
	uint32_t drv_id, drv_cfg;
	struct hakios_rpmh_layout l;

	if (rsc == 0) {
		tell("ddr: cannot map RSC (%#x)\n", hakios_board()->rpmh.rsc);
		return;
	}
	drv_id = rd(rsc + RSC_DRV_ID);
	drv_cfg = rd(rsc + RSC_DRV_CONFIG);
	l = RSC_MAJOR(drv_id) >= 3 ? RPMH_LAYOUT_V3 : RPMH_LAYOUT_V2;
	tell("ddr: RSC at %#x drv_id=%#x (v%u) drv_cfg=%#x tcs_off=%#x stride=%#x count=%u\n",
	    hakios_board()->rpmh.rsc, drv_id, RSC_MAJOR(drv_id), drv_cfg,
	    hakios_board()->rpmh.tcs_offset, RSC_TCS_STRIDE, tcs_count);
	for (unsigned t = 0; t < tcs_count; t++) {
		uint32_t enabled = rd(rsc + RSC_TCS(t, l.cmd_enable));

		for (unsigned c = 0; c < RSC_CMDS; c++) {
			uint32_t msgid = rd(rsc + RSC_TCS(t, l.msgid + l.stride * c));
			uint32_t address = rd(rsc + RSC_TCS(t, l.msgid + l.stride * c + 4));
			uint32_t data = rd(rsc + RSC_TCS(t, l.msgid + l.stride * c + 8));

			if (address == 0 && data == 0) {
				continue;
			}
			tell("ddr: slot set %u (%s) command %u%s: message %#x, address %#x, data %#x%s\n", t,
			    ddr_tcs_label(is_sm8950, t), c, enabled & (1u << c) ? " (on)" : "",
			    msgid, address, data, (address >> 16 & 0xf) == CMD_DB_BCM ? " <- a BCM" : "");
		}
	}
}

/*
 * The memory's bandwidth: a vote through RPMh on the bus clock managers of the memory controller
 * (MC0: the memory's clock) and of the shared hub in front of it with the system cache (SH0), plus
 * ACV (bit 3, kept on for this processor), and optionally MC4/SH4 when ddr_fp=1 is set and present
 * in cmd_db (SM8950 dcvs_fp).
 * ddr_vote=N: ceiling N instead of 16383. ddr_rest=N: vote left for the loader (default 1024).
 */
#define BCM_COMMIT              (1u << 30)
#define BCM_VALID               (1u << 29)
#define BCM_VOTE(x, y)          (BCM_COMMIT | BCM_VALID | ((uint32_t)(x) & 0x3fff) << 14 | ((uint32_t)(y) & 0x3fff))
#define BCM_ACV_APPS            8
#define DDR_REST                1024            /* the vote left for the loader (ddr_rest=N); see hakios_ddr_quiesce() */
#define DDR_DOWN_HYST_MS        250u            /* minimum dwell after upscale before stepping active DDR/LLCC down */

static vm_offset_t ddr_rsc;
static uint32_t ddr_mc0, ddr_sh0, ddr_acv, ddr_mc4, ddr_sh4;
static struct cmd_db_bcm ddr_aux_mc0, ddr_aux_sh0, ddr_aux_mc4, ddr_aux_sh4;
static bool ddr_voted, ddr_voted_mc0, ddr_voted_sh0, ddr_voted_mc4, ddr_voted_sh4;
static bool ddr_dyn_enabled;
static uint32_t ddr_cur_mc_vote, ddr_cur_sh_vote;
static unsigned ddr_cur_rank;
static uint64_t ddr_last_up_ticks;
static uint32_t ddr_runtime_writes;

/* Phase targets and path selection remain constant for an armed session.
 * Publish only after a successful transaction. Zero is never a phase code.
 * Mode 1 skips a redundant call, mode 2 is the locked accounting control. */
struct ddr_applied_cache {
    uint32_t mode, stamp, hits, same, held, errors;
    uint32_t writes[VENICE_DDR_AUDIO_SAFE+1];
};
static struct ddr_applied_cache ddr_cache;
static inline void ddr_cache_clear(void)
{
    __atomic_store_n(&ddr_cache.stamp, 0u, __ATOMIC_RELEASE);
}

#define DDR_PHASE_STOP          (1u << 8)
#define DDR_PHASE_MASK          (DDR_PHASE_STOP - 1u)
static uint32_t ddr_phase_state;
static uint32_t ddr_boot_vote;
static bool ddr_boot_acked;
static int ddr_last_coop_rc = -ENOTSUP;

#ifdef HAKIOS_MMIO_TEST
uint64_t hakios_ddr_test_ticks;
uint64_t hakios_ddr_test_freq_hz;
#endif

/* (bsd/dev/board/input.c: the RPMh command slots are the touch driver's and the Wi-Fi's too) */
extern void hakios_rpmh_lock(void);
extern void hakios_rpmh_unlock(void);

static inline uint64_t
ddr_timer_ticks(uint64_t *freq_out)
{
#ifdef HAKIOS_MMIO_TEST
	*freq_out = hakios_ddr_test_freq_hz ? hakios_ddr_test_freq_hz : 19200000ULL;
	return hakios_ddr_test_ticks;
#elif defined(__arm64__) || defined(__aarch64__)
	uint64_t frq = __builtin_arm_rsr64("CNTFRQ_EL0");
	*freq_out = frq ? frq : 19200000ULL;
	return __builtin_arm_rsr64("CNTVCT_EL0");
#else
	*freq_out = 1000000ULL;
	return 0ULL;
#endif
}

/*
 * SM8950 DDR & LLCC OPP profiles from vendor_boot-0-merged.dts:
 *   ddr_freq_table:  547000, 1353000, 1555000, 1708000, 2092000, 2736000, 3187000, 3686000, 4224000, 4761000, 5333000 kHz
 *   llcc_freq_table: 282000,  350000,  533000,  600000,  806000,  933000, 1066000, 1211000, 1350000 kHz
 *   qcom_memlat cpufreq-memfreq-tbl + dcvs_fp.ko ddrllcc_fp_commit:
 *     bcm_vote = (aux.width * target_khz) / (aux.unit / 1000), clamped to [1, ddr_boot_vote].
 */
static void
ddr_phase_profile(unsigned phase, uint32_t *ddr_khz, uint32_t *llcc_khz, uint32_t *pct, unsigned *rank)
{
	switch (phase) {
	case VENICE_DDR_DEEP_IDLE:
		*ddr_khz = 547000u;
		*llcc_khz = 282000u;
		*pct = 12u;
		*rank = 0u;
		break;
	case VENICE_DDR_AUDIO_SAFE:
		*ddr_khz = 1353000u;
		*llcc_khz = 350000u;
		*pct = 25u;
		*rank = 1u;
		break;
	case VENICE_DDR_IDLE:
		*ddr_khz = 2092000u;
		*llcc_khz = 600000u;
		*pct = 40u;
		*rank = 2u;
		break;
	case VENICE_DDR_LOAD:
		*ddr_khz = 3686000u;
		*llcc_khz = 1066000u;
		*pct = 72u;
		*rank = 3u;
		break;
	case VENICE_DDR_TOUCH:
	default:
		*ddr_khz = 5333000u;
		*llcc_khz = 1350000u;
		*pct = 100u;
		*rank = 4u;
		break;
	}
}

static uint32_t
ddr_calc_bcm_vote(const struct cmd_db_bcm *aux, uint32_t target_khz, uint32_t pct, uint32_t max_vote)
{
	uint64_t raw;

	if (max_vote == 0u) {
		return 0u;
	}
	if (pct >= 100u) {
		return max_vote;
	}
	if (aux != NULL && aux->unit >= 100000u && aux->width != 0u) {
		uint32_t unit_khz = aux->unit / 1000u;
		raw = ((uint64_t)aux->width * (uint64_t)target_khz) / (uint64_t)unit_khz;
	} else {
		raw = ((uint64_t)max_vote * (uint64_t)pct + 99ull) / 100ull;
	}
	if (raw < 1ull) {
		raw = 1ull;
	}
	if (raw > (uint64_t)max_vote) {
		raw = (uint64_t)max_vote;
	}
	return (uint32_t)raw;
}

static const char *ddr_rpmh_send(const uint32_t *address, const uint32_t *data, unsigned count);

int
venice_ddr_cooperate(unsigned phase)
{
	unsigned max_phase = ddr_dyn_enabled ? (unsigned)VENICE_DDR_AUDIO_SAFE : (unsigned)VENICE_DDR_EXIT;

	if (phase > max_phase) {
		return -EINVAL;
	}
	if (phase == VENICE_DDR_EXIT) {
		(void)__atomic_fetch_or(&ddr_phase_state, DDR_PHASE_STOP, __ATOMIC_ACQ_REL);
		ddr_cache_clear();
		return 0;
	}
	const uint32_t bit = 1u << phase;
	uint32_t seen = __atomic_load_n(&ddr_phase_state, __ATOMIC_ACQUIRE);
	while (!(seen & DDR_PHASE_STOP)) {
		if ((seen & bit) || __atomic_compare_exchange_n(&ddr_phase_state, &seen,
		    seen | bit, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
			break;
		}
	}
	if (seen & DDR_PHASE_STOP) {
		return -ECANCELED;
	}
	if (!ddr_dyn_enabled || !ddr_voted || ddr_rsc == 0 || ddr_boot_vote == 0u) {
		return -ENOTSUP;
	}

    /* A hit on an identical acknowledged phase needs no new BCM computation
     * or shared RPMh lock. Other phases, held requests and failures still
     * traverse the original lock, limits and hysteresis. */
    if (ddr_cache.mode == 1u &&
        __atomic_load_n(&ddr_cache.stamp, __ATOMIC_ACQUIRE) == phase + 1u) {
        if (__atomic_load_n(&ddr_phase_state, __ATOMIC_ACQUIRE) & DDR_PHASE_STOP) {
            return -ECANCELED;
        }
        (void)__atomic_fetch_add(&ddr_cache.hits, 1u, __ATOMIC_RELAXED);
        return 0;
    }

	uint32_t ddr_khz = 0, llcc_khz = 0, pct = 100u;
	unsigned want_rank = 4u;
	ddr_phase_profile(phase, &ddr_khz, &llcc_khz, &pct, &want_rank);

	const struct cmd_db_bcm *mc_aux = ddr_voted_mc0 ? &ddr_aux_mc0 : &ddr_aux_mc4;
	const struct cmd_db_bcm *sh_aux = ddr_voted_sh0 ? &ddr_aux_sh0 : &ddr_aux_sh4;
	uint32_t want_mc = ddr_calc_bcm_vote(mc_aux, ddr_khz, pct, ddr_boot_vote);
	uint32_t want_sh = ddr_calc_bcm_vote(sh_aux, llcc_khz, pct, ddr_boot_vote);

	uint32_t address[4], data[4];
	unsigned count = 0;
	if (ddr_voted_mc0) {
		address[count] = ddr_mc0;
		data[count++] = BCM_VOTE(want_mc, want_mc);
	}
	if (ddr_voted_sh0) {
		address[count] = ddr_sh0;
		data[count++] = BCM_VOTE(want_sh, want_sh);
	}
	if (ddr_voted_mc4) {
		address[count] = ddr_mc4;
		data[count++] = BCM_VOTE(want_mc, want_mc);
	}
	if (ddr_voted_sh4) {
		address[count] = ddr_sh4;
		data[count++] = BCM_VOTE(want_sh, want_sh);
	}
	if (count == 0u) {
		return -ENOTSUP;
	}

	hakios_rpmh_lock();
	if ((__atomic_load_n(&ddr_phase_state, __ATOMIC_ACQUIRE) & DDR_PHASE_STOP) != 0u) {
		hakios_rpmh_unlock();
		return -ECANCELED;
	}
	if (!ddr_dyn_enabled || !ddr_voted || ddr_rsc == 0 || ddr_boot_vote == 0u) {
		hakios_rpmh_unlock();
		return -ENOTSUP;
	}

	if ((ddr_voted_mc0 || ddr_voted_mc4) && (ddr_voted_sh0 || ddr_voted_sh4)) {
		if (want_mc == ddr_cur_mc_vote && want_sh == ddr_cur_sh_vote) {
			if (ddr_cache.mode) ddr_cache.same++;
			hakios_rpmh_unlock();
			return 0;
		}
	} else if ((ddr_voted_mc0 || ddr_voted_mc4) && want_mc == ddr_cur_mc_vote) {
		if (ddr_cache.mode) ddr_cache.same++;
		hakios_rpmh_unlock();
		return 0;
	} else if ((ddr_voted_sh0 || ddr_voted_sh4) && want_sh == ddr_cur_sh_vote) {
		if (ddr_cache.mode) ddr_cache.same++;
		hakios_rpmh_unlock();
		return 0;
	}

	uint64_t freq_hz = 0;
	uint64_t now_ticks = ddr_timer_ticks(&freq_hz);
	/* Anti-thrash dwell guard: active downscales wait DDR_DOWN_HYST_MS after an upscale;
	 * upscales and explicit screen-off sleep phases (DEEP_IDLE / AUDIO_SAFE) apply immediately. */
	if (want_rank < ddr_cur_rank && phase <= VENICE_DDR_TOUCH &&
	    ddr_last_up_ticks != 0ULL && now_ticks >= ddr_last_up_ticks) {
		uint64_t hyst_ticks = (freq_hz * (uint64_t)DDR_DOWN_HYST_MS) / 1000ULL;
		if (now_ticks - ddr_last_up_ticks < hyst_ticks) {
			if (ddr_cache.mode) ddr_cache.held++;
			hakios_rpmh_unlock();
			return 0;
		}
	}

    /* Invalidate before issuing a possibly different vote, not on an
     * unacknowledged downscale request that the guard deliberately held. */
    if (ddr_cache.mode == 1u) ddr_cache_clear();
	const char *problem = ddr_rpmh_send(address, data, count);
	if (problem != NULL) {
		if (ddr_cache.mode) ddr_cache.errors++;
		ddr_last_coop_rc = -EIO;
		hakios_rpmh_unlock();
		return -EIO;
	}
	if (want_rank > ddr_cur_rank && now_ticks != 0ULL) {
		ddr_last_up_ticks = now_ticks;
	}
	ddr_cur_mc_vote = want_mc;
	ddr_cur_sh_vote = want_sh;
	ddr_cur_rank = want_rank;
	ddr_runtime_writes++;
    if (ddr_cache.mode) {
        ddr_cache.writes[phase]++;
        if (ddr_cache.mode == 1u &&
            !(__atomic_load_n(&ddr_phase_state, __ATOMIC_ACQUIRE) & DDR_PHASE_STOP)) {
            __atomic_store_n(&ddr_cache.stamp, phase + 1u, __ATOMIC_RELEASE);
        }
    }
	ddr_last_coop_rc = 0;
	hakios_rpmh_unlock();
	return 0;
}

/* What RPMh is told for the bus clock manager of that name (plus its unit/width); 0: the command database has none. */
static uint32_t
cmd_db_bcm_lookup(const char *name, struct cmd_db_bcm *aux_out)
{
	const struct cmd_db_header *db = (const struct cmd_db_header *)ml_io_map_wcomb(hakios_board()->rpmh.cmd_db, CMD_DB_SIZE);
	unsigned slave = 0, length = 0;
	const struct cmd_db_entry *entry = db != NULL ? hakios_cmd_db_find(db, CMD_DB_SIZE, name, CMD_DB_BCM, &slave) : NULL;

	if (aux_out != NULL) {
		*aux_out = (struct cmd_db_bcm){ 0 };
	}
	if (entry == NULL) {
		return 0;
	}
	if (aux_out != NULL) {
		const uint8_t *raw = hakios_cmd_db_data(db, CMD_DB_SIZE, slave, entry, &length);
		if (raw != NULL && length >= sizeof(*aux_out)) {
			memcpy(aux_out, raw, sizeof(*aux_out));
		}
	}
	return entry->address;
}

/* A request through command slot set 0, and the wait until RPMh has done it (board/rpmh.h); what went wrong is said, and returned. */
static const char *
ddr_rpmh_send(const uint32_t *address, const uint32_t *data, unsigned count)
{
	const char *problem = hakios_rpmh_send_rsc(ddr_rsc, hakios_board()->rpmh.tcs_offset, address, data, count);

	if (problem != NULL) {
		tell("ddr: RPMh: %s\n", problem);
	}
	return problem;
}

static bool
ddr_rpmh_write(const uint32_t *address, const uint32_t *data, unsigned count)
{
	return ddr_rpmh_send(address, data, count) == NULL;
}

static void
ddr_raise(void)
{
	uint32_t vote = 0x3fff, want_fp = 0, dv_arg = 0, dyn_arg = 0;
	uint32_t address[5], data[5];
	unsigned count = 0;
	bool has_base, has_fp_any = false, v_mc0 = false, v_sh0 = false, v_mc4 = false, v_sh4 = false;
	const char *problem;

	ddr_voted = false;
	ddr_voted_mc0 = ddr_voted_sh0 = ddr_voted_mc4 = ddr_voted_sh4 = false;
	ddr_dyn_enabled = false;
	ddr_cur_mc_vote = ddr_cur_sh_vote = 0;
	ddr_cur_rank = 4u;
	ddr_last_up_ticks = 0ULL;
	ddr_runtime_writes = 0u;
    ddr_cache = (struct ddr_applied_cache){0};
	ddr_phase_state = 0u;
	ddr_last_coop_rc = -ENOTSUP;

	PE_parse_boot_argn("ddr_vote", &vote, sizeof(vote));
	want_fp = venice_desktop_u32("ddr_fp", 1u);
	ddr_mc0 = cmd_db_bcm_lookup("MC0", &ddr_aux_mc0);
	ddr_sh0 = cmd_db_bcm_lookup("SH0", &ddr_aux_sh0);
	ddr_acv = cmd_db_bcm_lookup("ACV", NULL);
	ddr_mc4 = want_fp ? cmd_db_bcm_lookup("MC4", &ddr_aux_mc4) : 0;
	ddr_sh4 = want_fp ? cmd_db_bcm_lookup("SH4", &ddr_aux_sh4) : 0;
	has_base = ddr_mc0 != 0 && ddr_sh0 != 0 && ddr_acv != 0;
	has_fp_any = want_fp != 0 && (ddr_mc4 != 0 || ddr_sh4 != 0);
	if (vote == 0 || vote > 0x3fff || (!has_base && !has_fp_any)) {
		tell("ddr: no vote (MC0 %#x, SH0 %#x, ACV %#x, MC4 %#x, SH4 %#x, fp %u, vote %u)\n",
		    ddr_mc0, ddr_sh0, ddr_acv, ddr_mc4, ddr_sh4, want_fp, vote);
		return;
	}
	if (has_base) {
		address[count] = ddr_mc0;
		data[count++] = BCM_VOTE(vote, vote);
		v_mc0 = true;
		address[count] = ddr_sh0;
		data[count++] = BCM_VOTE(vote, vote);
		v_sh0 = true;
		address[count] = ddr_acv;
		data[count++] = BCM_VOTE(0, BCM_ACV_APPS);
	} else if (ddr_acv != 0) {
		address[count] = ddr_acv;
		data[count++] = BCM_VOTE(0, BCM_ACV_APPS);
	}
	if (want_fp != 0 && ddr_mc4 != 0) {
		address[count] = ddr_mc4;
		data[count++] = BCM_VOTE(vote, vote);
		v_mc4 = true;
	}
	if (want_fp != 0 && ddr_sh4 != 0) {
		address[count] = ddr_sh4;
		data[count++] = BCM_VOTE(vote, vote);
		v_sh4 = true;
	}
	ddr_rsc = ml_io_map(hakios_board()->rpmh.rsc, RSC_SIZE);
	if (ddr_rsc == 0) {
		tell("ddr: cannot map RSC (%#x)\n", hakios_board()->rpmh.rsc);
		return;
	}
	hakios_rpmh_lock();
	problem = ddr_rpmh_send(address, data, count);
	hakios_rpmh_unlock();
	/*
	 * A request without an answer was triggered all the same, and may well be in force: it is given back at the run's end
	 * like one that was answered (else the loader and the next kernel run with the memory at its top)
	 */
	ddr_voted = problem == NULL || strcmp(problem, RPMH_SAYS_NO_ANSWER) == 0;     /* (the words, not where they are) */
	if (ddr_voted) {
		ddr_boot_vote = vote;
		ddr_boot_acked = problem == NULL;
		ddr_voted_mc0 = v_mc0;
		ddr_voted_sh0 = v_sh0;
		ddr_voted_mc4 = v_mc4;
		ddr_voted_sh4 = v_sh4;
		ddr_cur_mc_vote = vote;
		ddr_cur_sh_vote = vote;
		ddr_cur_rank = 4u;
		if (ddr_is_sm8950() && problem == NULL) {
			bool has_dyn = PE_parse_boot_argn("ddr_dyn", &dyn_arg, sizeof(dyn_arg));
			bool has_dv = PE_parse_boot_argn("dv", &dv_arg, sizeof(dv_arg)) &&
			    (dv_arg == 1u || dv_arg == 2u);
			ddr_dyn_enabled = has_dyn ? (dyn_arg != 0u) : has_dv;
			if (ddr_dyn_enabled) {
                uint32_t mode = 0;
                if (PE_parse_boot_argn("ddr_cache", &mode, sizeof(mode)) && (mode == 1u || mode == 2u))
                    ddr_cache.mode = mode;
				ddr_last_coop_rc = 0;
			}
		}
	}
	if (want_fp != 0) {
		tell("ddr: memory bandwidth vote %u on MC0 (%#x) SH0 (%#x) MC4 (%#x) SH4 (%#x) ACV (%#x)%s\n",
		    vote, v_mc0 ? ddr_mc0 : 0, v_sh0 ? ddr_sh0 : 0, v_mc4 ? ddr_mc4 : 0, v_sh4 ? ddr_sh4 : 0,
		    ddr_acv, problem == NULL ? "" : ddr_voted ? ": FAILED, or perhaps not: given back at the run's end all the same" : ": FAILED");
	} else {
		tell("ddr: memory bandwidth vote %u on MC0 (%#x) and SH0 (%#x)%s\n", vote, ddr_mc0, ddr_sh0,
		    problem == NULL ? "" : ddr_voted ? ": FAILED, or perhaps not: given back at the run's end all the same" : ": FAILED");
	}
}

/* On the way back to the loader (osfmk/arm64/loader_return.c: loader_return(), whatever the reason; the other processors are stopped) */
void
hakios_ddr_quiesce(void)
{
	uint32_t address[4], data[4];
	uint32_t rest = DDR_REST, word;
	unsigned count = 0;
	bool done;

	const uint32_t requests = __atomic_fetch_or(&ddr_phase_state, DDR_PHASE_STOP,
	    __ATOMIC_ACQ_REL) & DDR_PHASE_MASK;
	ddr_cache_clear();
	hakios_cpufreq_quiesce();       /* the cores' groups at their top rows, the cache slices as they were (cpufreq.c) */
	if (!ddr_voted) {
		return;
	}
	ddr_voted = false;
	ddr_dyn_enabled = false;
	PE_parse_boot_argn("ddr_rest", &rest, sizeof(rest));
	rest = MIN(rest, 0x3fff);
	word = rest != 0 ? BCM_VOTE(rest, rest) : BCM_COMMIT;     /* 0: no request */
	if (ddr_voted_mc0) {
		address[count] = ddr_mc0;
		data[count++] = word;
		ddr_voted_mc0 = false;
	}
	if (ddr_voted_sh0) {
		address[count] = ddr_sh0;
		data[count++] = word;
		ddr_voted_sh0 = false;
	}
	if (ddr_voted_mc4) {
		address[count] = ddr_mc4;
		data[count++] = word;
		ddr_voted_mc4 = false;
	}
	if (ddr_voted_sh4) {
		address[count] = ddr_sh4;
		data[count++] = word;
		ddr_voted_sh4 = false;
	}
	if (count == 0 || ddr_rsc == 0) {
		return;
	}
	done = ddr_rpmh_write(address, data, count);
	tell("ddr: memory bandwidth vote %u for the loader: %s\n", rest, done ? "done" : "FAILED");
	if (requests != 0u) {
        if (ddr_cache.mode) {
            tell("VENICE-DDR-EFFECT: mode=%u hit=%u same=%u held=%u fail=%u idle=%u load=%u touch=%u sleep=%u audio=%u\n",
                 ddr_cache.mode, __atomic_load_n(&ddr_cache.hits, __ATOMIC_RELAXED),
                 ddr_cache.same, ddr_cache.held, ddr_cache.errors,
                 ddr_cache.writes[VENICE_DDR_IDLE], ddr_cache.writes[VENICE_DDR_LOAD],
                 ddr_cache.writes[VENICE_DDR_TOUCH], ddr_cache.writes[VENICE_DDR_DEEP_IDLE],
                 ddr_cache.writes[VENICE_DDR_AUDIO_SAFE]);
        }
		/* Only after the original handback. Preserve exact prefix compatibility with ddr_v2 parsers. */
		tell("VENICE-DDR-COOP: phases=0x%x rc=%d boot_vote=%u ack=%u paths=%u runtime_writes=%u\n",
		    requests, ddr_last_coop_rc, ddr_boot_vote, ddr_boot_acked ? 1u : 0u, count, ddr_runtime_writes);
	}
}

/* `with_cpufreq': the cores' clocks are raised as well (boot-arg cpufreq=1), which is when more memory is wanted. */
void
hakios_ddr_init(bool with_cpufreq)
{
	uint32_t level;
	bool has_ddr;

	if (venice_desktop_enabled()) {
		level = venice_desktop_u32("ddr", 2u);
		has_ddr = true;
	} else {
		level = ddr_is_venice() ? 0 : 2;
		has_ddr = PE_parse_boot_argn("ddr", &level, sizeof(level));
	}

	if (level == 0 || (level == 2 && !with_cpufreq && !has_ddr)) {
		return;                 /* not asked for: nothing read, nothing said */
	}
	if (!hakios_board_has(HAKIOS_HAS_DDR_RPMH)) {
		tell("ddr: no RPMh vote on this board (its board.dts lists no \"ddr-rpmh\")\n");
	} else if (hakios_board()->rpmh.cmd_db == 0 || hakios_board()->rpmh.rsc == 0) {
		tell("ddr: no RPMh vote: the SoC file has no rpmh { }\n");
	} else if (level == 1) {
		ddr_look();
		ddr_slots();
	} else if (level == 2) {
		ddr_raise();
	}
}
