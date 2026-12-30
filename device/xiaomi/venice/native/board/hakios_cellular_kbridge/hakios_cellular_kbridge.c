/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * hakios_cellular_kbridge.c -- Kernel /dev/hakios_cellular char device and
 * dynamic kern.hakios.cellular.* sysctl bridge matching HakiosCellular v5
 * (platform/ios-24c69-cellular-xpc-v5/src/hakios_cellular.h) byte-for-byte.
 *
 * Safety & honesty invariants:
 *   - Default cellular=0: zero cdevsw_add, zero devfs_make_node, zero
 *     sysctl_register_oid, zero logs.
 *   - cellular=1 (RO probe) or MPSS off: /dev/hakios_cellular and
 *     kern.hakios.cellular.{snapshot,ims_pdn} fail closed with -ENODEV so
 *     HakiosCellular v5 honestly reports kernel_link_state="unavailable".
 *   - rmtfs_ro_ufs=1 and rmtfs_flush_rc=-30 (-EROFS) unconditionally forced.
 *   - HKCELL_KABI_VOICE_CS_2G3G (2) unconditionally rejected (-95 / EOPNOTSUPP).
 *   - Dynamic sysctls registered via OID_MUTABLE_ANCHOR + sysctl_register_oid
 *     with ZERO __init_entry_set and ZERO __sysctl_set growth.
 */
#include "hakios_cell_kabi.h"

/* =========================================================================
 * Freestanding integer helpers (zero _bzero / dc zva / FP / SIMD)
 * ========================================================================= */
static void
kcell_memzero(void *dst, size_t n)
{
	volatile uint8_t *p = (volatile uint8_t *)dst;
	for (size_t i = 0u; i < n; i++) {
		p[i] = 0u;
	}
}

static bool
kcell_has_nul(const char *s, size_t cap)
{
	for (size_t i = 0u; i < cap; i++) {
		if (s[i] == '\0') {
			return true;
		}
	}
	return false;
}

#ifndef VENICE_IPA_HOST_TEST
static bool
kcell_streq(const char *a, const char *b)
{
	if (a == NULL || b == NULL) {
		return false;
	}
	for (size_t i = 0u; i < 64u; i++) {
		if (a[i] != b[i]) {
			return false;
		}
		if (a[i] == '\0') {
			return true;
		}
	}
	return false;
}
#endif

static void
kcell_copy_cstr(char *dst, size_t cap, const char *src)
{
	size_t i = 0u;
	if (dst == NULL || cap == 0u) {
		return;
	}
	if (src == NULL) {
		dst[0] = '\0';
		return;
	}
	while (i + 1u < cap && src[i] != '\0') {
		dst[i] = src[i];
		i++;
	}
	dst[i] = '\0';
}

/* =========================================================================
 * Validation & Safety Enforcement
 * ========================================================================= */
static int
kcell_validate_snapshot_in(const struct hkcell_kioctl_snapshot *s)
{
	if (s == NULL) {
		return HKCELL_ERR_EINVAL;
	}
	if (s->magic != HKCELL_KABI_MAGIC ||
	    s->version != HKCELL_KABI_VERSION ||
	    s->size != (uint16_t)sizeof(*s)) {
		return HKCELL_ERR_EPROTO;
	}
	if (s->signal_bars > 4u || s->rat_tech > (uint8_t)HKCELL_KABI_RAT_NR_SA) {
		return HKCELL_ERR_EBADMSG;
	}
	if (s->rsrp_dbm < -160 || s->rsrp_dbm > -20) {
		return HKCELL_ERR_EBADMSG;
	}
	if (s->mcc > 999u || s->mnc > 999u) {
		return HKCELL_ERR_EBADMSG;
	}
	if (s->registered != 0u && s->mcc < 100u) {
		return HKCELL_ERR_EBADMSG;
	}
	if (s->mnc_digits != 0u && s->mnc_digits != 2u && s->mnc_digits != 3u) {
		return HKCELL_ERR_EBADMSG;
	}
	if (s->mnc_digits == 2u && s->mnc > 99u) {
		return HKCELL_ERR_EBADMSG;
	}
	if (s->data_mux_id == 255u) {
		return HKCELL_ERR_EBADMSG;
	}
	if (!kcell_has_nul(s->carrier_name, sizeof(s->carrier_name)) ||
	    !kcell_has_nul(s->iso_country_code, sizeof(s->iso_country_code)) ||
	    !kcell_has_nul(s->iccid, sizeof(s->iccid)) ||
	    !kcell_has_nul(s->imsi, sizeof(s->imsi)) ||
	    !kcell_has_nul(s->pdp_ifname, sizeof(s->pdp_ifname))) {
		return HKCELL_ERR_EBADMSG;
	}
	return 0;
}

static int
kcell_validate_ims_in(const struct hkcell_kioctl_ims_pdn *ims, uint8_t data_mux_id)
{
	if (ims == NULL) {
		return HKCELL_ERR_EINVAL;
	}
	if (ims->magic != HKCELL_KABI_MAGIC ||
	    ims->version != HKCELL_KABI_VERSION ||
	    ims->size != (uint16_t)sizeof(*ims)) {
		return HKCELL_ERR_EPROTO;
	}
	if (ims->ims_pdp_up != 0u &&
	    (ims->ims_mux_id == 0u || ims->ims_mux_id == data_mux_id)) {
		return HKCELL_ERR_EINVAL;
	}
	if (!kcell_has_nul(ims->ims_ifname, sizeof(ims->ims_ifname))) {
		return HKCELL_ERR_EBADMSG;
	}
	return 0;
}

static void
kcell_sanitize_snapshot_out(const struct hkcell_kbridge_state *st,
			    struct hkcell_kioctl_snapshot *s)
{
	s->magic = HKCELL_KABI_MAGIC;
	s->version = HKCELL_KABI_VERSION;
	s->size = (uint16_t)sizeof(*s);
	/* Hard safety red line: read-only UFS EFS unconditionally enforced. */
	s->rmtfs_ro_ufs = 1u;
	s->rmtfs_flush_rc = HAKIOS_RMTFS_EROFS;
	if (s->data_mux_id == 0u) {
		s->data_mux_id = HKCELL_DEFAULT_DATA_MUX_ID;
	}
	if (s->pdp_ifname[0] == '\0') {
		kcell_copy_cstr(s->pdp_ifname, sizeof(s->pdp_ifname), HKCELL_DEFAULT_PDP_IFNAME);
	}
	if (st->airplane_mode || s->airplane_mode != 0u) {
		s->airplane_mode = 1u;
		s->cellular_data_enabled = 0u;
		s->registered = 0u;
		s->roaming = 0u;
		s->pdp_up = 0u;
		s->rat_tech = (uint8_t)HKCELL_KABI_RAT_NONE;
		s->signal_bars = 0u;
		s->rsrp_dbm = -140;
		s->rsrq_db = 0;
		s->snr_tenth_db = 0;
		s->mcc = 0u;
		s->mnc = 0u;
		s->mnc_digits = 0u;
		s->tac = 0u;
		s->cell_id = 0ULL;
		s->iso_country_code[0] = '\0';
		kcell_copy_cstr(s->carrier_name, sizeof(s->carrier_name), "Airplane Mode");
	} else if (s->sim_present == 0u || s->pin_locked != 0u || s->registered == 0u) {
		s->registered = 0u;
		s->roaming = 0u;
		s->pdp_up = 0u;
		s->rat_tech = (uint8_t)HKCELL_KABI_RAT_NONE;
		s->signal_bars = 0u;
		s->rsrp_dbm = -140;
		s->rsrq_db = 0;
		s->snr_tenth_db = 0;
		s->mcc = 0u;
		s->mnc = 0u;
		s->mnc_digits = 0u;
		s->tac = 0u;
		s->cell_id = 0ULL;
		s->iso_country_code[0] = '\0';
		if (s->sim_present == 0u) {
			s->iccid[0] = '\0';
			s->imsi[0] = '\0';
		}
		kcell_copy_cstr(s->carrier_name, sizeof(s->carrier_name), "No Service");
	} else {
		if (s->cellular_data_enabled == 0u) {
			s->pdp_up = 0u;
		}
		s->carrier_name[sizeof(s->carrier_name) - 1u] = '\0';
		s->iso_country_code[sizeof(s->iso_country_code) - 1u] = '\0';
		s->iccid[sizeof(s->iccid) - 1u] = '\0';
		s->imsi[sizeof(s->imsi) - 1u] = '\0';
	}
	s->pdp_ifname[sizeof(s->pdp_ifname) - 1u] = '\0';
}

/* =========================================================================
 * Pure-C Bridge State Machine (host & kernel)
 * ========================================================================= */
void
hakios_cell_kbridge_init(struct hkcell_kbridge_state *st, uint32_t boot_cellular)
{
	if (st == NULL) {
		return;
	}
	kcell_memzero(st, sizeof(*st));
	st->initialized = true;
	st->boot_cellular = boot_cellular;
	st->voice_mode = (uint32_t)HKCELL_KABI_VOICE_NONE;
}

int
hakios_cell_kbridge_set_provider(struct hkcell_kbridge_state *st,
				 const struct hkcell_kbridge_provider *prov)
{
	if (st == NULL || !st->initialized || prov == NULL) {
		return HKCELL_ERR_EINVAL;
	}
	if (prov->abi_magic != HKCELL_KABI_MAGIC ||
	    prov->abi_version != HKCELL_KABI_VERSION ||
	    prov->struct_size != (uint16_t)sizeof(*prov)) {
		return HKCELL_ERR_EPROTO;
	}
	st->provider = *prov;
	st->live_provider_bound = true;
	return 0;
}

void
hakios_cell_kbridge_clear_provider(struct hkcell_kbridge_state *st)
{
	if (st == NULL) {
		return;
	}
	kcell_memzero(&st->provider, sizeof(st->provider));
	st->live_provider_bound = false;
	st->has_cached_snapshot = false;
	st->has_cached_ims = false;
	kcell_memzero(&st->cached_snapshot, sizeof(st->cached_snapshot));
	kcell_memzero(&st->cached_ims, sizeof(st->cached_ims));
}

int
hakios_cell_kbridge_publish_snapshot(struct hkcell_kbridge_state *st,
				     const struct hkcell_kioctl_snapshot *snap)
{
	int rc;
	struct hkcell_kioctl_snapshot copy;

	if (st == NULL || !st->initialized || snap == NULL) {
		return HKCELL_ERR_EINVAL;
	}
	if (st->boot_cellular < 2u) {
		/* Fail-closed: RO probe / disabled mode never publishes fake telemetry. */
		return HKCELL_ERR_ENODEV;
	}
	rc = kcell_validate_snapshot_in(snap);
	if (rc != 0) {
		return rc;
	}
	copy = *snap;
	kcell_sanitize_snapshot_out(st, &copy);
	st->cached_snapshot = copy;
	st->has_cached_snapshot = true;
	st->data_enabled = (copy.cellular_data_enabled != 0u);
	st->airplane_mode = (copy.airplane_mode != 0u);
	return 0;
}

int
hakios_cell_kbridge_publish_ims_pdn(struct hkcell_kbridge_state *st,
				    const struct hkcell_kioctl_ims_pdn *ims)
{
	uint8_t dmux;
	int rc;
	struct hkcell_kioctl_ims_pdn copy;

	if (st == NULL || !st->initialized || ims == NULL) {
		return HKCELL_ERR_EINVAL;
	}
	if (st->boot_cellular < 2u) {
		return HKCELL_ERR_ENODEV;
	}
	dmux = (st->has_cached_snapshot && st->cached_snapshot.data_mux_id != 0u) ?
	       st->cached_snapshot.data_mux_id : HKCELL_DEFAULT_DATA_MUX_ID;
	rc = kcell_validate_ims_in(ims, dmux);
	if (rc != 0) {
		return rc;
	}
	copy = *ims;
	copy.magic = HKCELL_KABI_MAGIC;
	copy.version = HKCELL_KABI_VERSION;
	copy.size = (uint16_t)sizeof(copy);
	if (copy.ims_ifname[0] == '\0') {
		kcell_copy_cstr(copy.ims_ifname, sizeof(copy.ims_ifname), HKCELL_DEFAULT_IMS_IFNAME);
	}
	if (st->airplane_mode) {
		copy.ims_pdp_up = 0u;
	}
	st->cached_ims = copy;
	st->has_cached_ims = true;
	return 0;
}

void
hakios_cell_kbridge_clear_telemetry(struct hkcell_kbridge_state *st)
{
	if (st == NULL) {
		return;
	}
	st->has_cached_snapshot = false;
	st->has_cached_ims = false;
	kcell_memzero(&st->cached_snapshot, sizeof(st->cached_snapshot));
	kcell_memzero(&st->cached_ims, sizeof(st->cached_ims));
}

static bool
kcell_mpss_available(const struct hkcell_kbridge_state *st)
{
	if (st == NULL || !st->initialized || st->boot_cellular < 2u) {
		return false;
	}
	if (st->live_provider_bound && st->provider.is_mpss_ready != NULL) {
		return st->provider.is_mpss_ready(st->provider.ctx);
	}
	return st->has_cached_snapshot;
}

int
hakios_cell_kbridge_read_snapshot(struct hkcell_kbridge_state *st,
				  struct hkcell_kioctl_snapshot *out)
{
	struct hkcell_kioctl_snapshot tmp;
	int rc;

	if (st == NULL || !st->initialized || out == NULL) {
		return HKCELL_ERR_EINVAL;
	}
	if (!kcell_mpss_available(st)) {
		st->stats.ioctl_snapshot_unavail++;
		return HKCELL_ERR_ENODEV;
	}
	kcell_memzero(&tmp, sizeof(tmp));
	if (st->live_provider_bound && st->provider.read_snapshot != NULL) {
		rc = st->provider.read_snapshot(st->provider.ctx, &tmp);
		if (rc != 0) {
			st->stats.ioctl_snapshot_unavail++;
			return rc;
		}
		rc = kcell_validate_snapshot_in(&tmp);
		if (rc != 0) {
			st->stats.ioctl_snapshot_unavail++;
			return rc;
		}
	} else if (st->has_cached_snapshot) {
		tmp = st->cached_snapshot;
	} else {
		st->stats.ioctl_snapshot_unavail++;
		return HKCELL_ERR_ENODEV;
	}

	kcell_sanitize_snapshot_out(st, &tmp);
	*out = tmp;
	st->stats.ioctl_snapshot_ok++;
	return 0;
}

int
hakios_cell_kbridge_read_ims_pdn(struct hkcell_kbridge_state *st,
				 struct hkcell_kioctl_ims_pdn *out)
{
	struct hkcell_kioctl_ims_pdn tmp;
	uint8_t dmux;
	int rc;

	if (st == NULL || !st->initialized || out == NULL) {
		return HKCELL_ERR_EINVAL;
	}
	if (!kcell_mpss_available(st)) {
		st->stats.ioctl_ims_unavail++;
		return HKCELL_ERR_ENODEV;
	}
	dmux = (st->has_cached_snapshot && st->cached_snapshot.data_mux_id != 0u) ?
	       st->cached_snapshot.data_mux_id : HKCELL_DEFAULT_DATA_MUX_ID;
	kcell_memzero(&tmp, sizeof(tmp));
	if (st->live_provider_bound && st->provider.read_ims_pdn != NULL) {
		rc = st->provider.read_ims_pdn(st->provider.ctx, &tmp);
		if (rc != 0) {
			st->stats.ioctl_ims_unavail++;
			return rc;
		}
		rc = kcell_validate_ims_in(&tmp, dmux);
		if (rc != 0) {
			st->stats.ioctl_ims_unavail++;
			return rc;
		}
	} else if (st->has_cached_ims) {
		tmp = st->cached_ims;
	} else {
		st->stats.ioctl_ims_unavail++;
		return HKCELL_ERR_ENODEV;
	}

	tmp.magic = HKCELL_KABI_MAGIC;
	tmp.version = HKCELL_KABI_VERSION;
	tmp.size = (uint16_t)sizeof(tmp);
	if (tmp.ims_ifname[0] == '\0') {
		kcell_copy_cstr(tmp.ims_ifname, sizeof(tmp.ims_ifname), HKCELL_DEFAULT_IMS_IFNAME);
	}
	if (st->airplane_mode) {
		tmp.ims_pdp_up = 0u;
	}
	*out = tmp;
	st->stats.ioctl_ims_ok++;
	return 0;
}

int
hakios_cell_kbridge_set_data_enabled(struct hkcell_kbridge_state *st, bool enabled)
{
	int rc;

	if (st == NULL || !st->initialized) {
		return HKCELL_ERR_EINVAL;
	}
	if (st->boot_cellular < 2u || !st->live_provider_bound ||
	    st->provider.set_data_enabled == NULL) {
		st->stats.ioctl_ctrl_err++;
		return HKCELL_ERR_ENODEV;
	}
	rc = st->provider.set_data_enabled(st->provider.ctx, enabled);
	if (rc != 0) {
		st->stats.ioctl_ctrl_err++;
		return rc;
	}
	st->data_enabled = enabled;
	if (st->has_cached_snapshot) {
		st->cached_snapshot.cellular_data_enabled = enabled ? 1u : 0u;
		if (!enabled) {
			st->cached_snapshot.pdp_up = 0u;
		}
	}
	st->stats.ioctl_ctrl_ok++;
	return 0;
}

int
hakios_cell_kbridge_set_airplane_mode(struct hkcell_kbridge_state *st, bool enabled)
{
	int rc;

	if (st == NULL || !st->initialized) {
		return HKCELL_ERR_EINVAL;
	}
	if (enabled) {
		/* Fail-closed local suppression whenever airplane mode is requested. */
		st->airplane_mode = true;
		st->data_enabled = false;
		if (st->has_cached_snapshot) {
			kcell_sanitize_snapshot_out(st, &st->cached_snapshot);
		}
		if (st->has_cached_ims) {
			st->cached_ims.ims_pdp_up = 0u;
		}
	}
	if (st->boot_cellular < 2u || !st->live_provider_bound ||
	    st->provider.set_airplane_mode == NULL) {
		st->stats.ioctl_ctrl_err++;
		return HKCELL_ERR_ENODEV;
	}
	rc = st->provider.set_airplane_mode(st->provider.ctx, enabled);
	if (rc != 0) {
		st->stats.ioctl_ctrl_err++;
		return rc;
	}
	st->airplane_mode = enabled;
	if (st->has_cached_snapshot) {
		st->cached_snapshot.airplane_mode = enabled ? 1u : 0u;
		kcell_sanitize_snapshot_out(st, &st->cached_snapshot);
	}
	st->stats.ioctl_ctrl_ok++;
	return 0;
}

int
hakios_cell_kbridge_set_volte_mode(struct hkcell_kbridge_state *st,
				   uint32_t voice_mode, uint32_t stream_id)
{
	int rc;

	if (st == NULL || !st->initialized) {
		return HKCELL_ERR_EINVAL;
	}
	/* Hard safety invariant: retired 2G/3G CS fallback ALWAYS rejected. */
	if (voice_mode == (uint32_t)HKCELL_KABI_VOICE_CS_2G3G) {
		st->stats.cs_fallback_rejected++;
		return HKCELL_ERR_EOPNOTSUPP;
	}
	if (voice_mode != (uint32_t)HKCELL_KABI_VOICE_NONE &&
	    voice_mode != (uint32_t)HKCELL_KABI_VOICE_VOLTE_IMSD) {
		return HKCELL_ERR_EINVAL;
	}
	if (st->boot_cellular < 2u || !st->live_provider_bound ||
	    st->provider.set_volte_mode == NULL) {
		return HKCELL_ERR_ENODEV;
	}
	rc = st->provider.set_volte_mode(st->provider.ctx, voice_mode, stream_id);
	if (rc != 0) {
		return rc;
	}
	st->voice_mode = voice_mode;
	st->adsp_voice_stream_id = (voice_mode == (uint32_t)HKCELL_KABI_VOICE_NONE) ?
				   0u : stream_id;
	st->stats.ioctl_volte_ok++;
	return 0;
}

int
hakios_cell_kbridge_ioctl(struct hkcell_kbridge_state *st,
			  unsigned long cmd, void *data)
{
	if (st == NULL || !st->initialized) {
		return HKCELL_ERR_ENODEV;
	}
	if (data == NULL) {
		return HKCELL_ERR_EINVAL;
	}
	if (cmd == HKCELL_IOR_SNAPSHOT) {
		return hakios_cell_kbridge_read_snapshot(
			st, (struct hkcell_kioctl_snapshot *)data);
	}
	if (cmd == HKCELL_IOR_IMS_PDN) {
		return hakios_cell_kbridge_read_ims_pdn(
			st, (struct hkcell_kioctl_ims_pdn *)data);
	}
	if (cmd == HKCELL_IOW_CTRL) {
		const struct hkcell_kioctl_ctrl *ctl =
			(const struct hkcell_kioctl_ctrl *)data;
		if (ctl->magic != HKCELL_KABI_MAGIC ||
		    ctl->version != HKCELL_KABI_VERSION ||
		    ctl->size != (uint16_t)sizeof(*ctl)) {
			st->stats.ioctl_ctrl_err++;
			return HKCELL_ERR_EPROTO;
		}
		if (ctl->value > 1u) {
			st->stats.ioctl_ctrl_err++;
			return HKCELL_ERR_EINVAL;
		}
		if (ctl->cmd == HKCELL_CTRL_CMD_DATA_ENABLED) {
			return hakios_cell_kbridge_set_data_enabled(st, ctl->value != 0u);
		}
		if (ctl->cmd == HKCELL_CTRL_CMD_AIRPLANE_MODE) {
			return hakios_cell_kbridge_set_airplane_mode(st, ctl->value != 0u);
		}
		st->stats.ioctl_ctrl_err++;
		return HKCELL_ERR_EINVAL;
	}
	if (cmd == HKCELL_IOW_VOLTE) {
		const struct hkcell_kioctl_volte *vol =
			(const struct hkcell_kioctl_volte *)data;
		if (vol->magic != HKCELL_KABI_MAGIC ||
		    vol->version != HKCELL_KABI_VERSION ||
		    vol->size != (uint16_t)sizeof(*vol)) {
			return HKCELL_ERR_EPROTO;
		}
		return hakios_cell_kbridge_set_volte_mode(
			st, vol->voice_mode, vol->adsp_voice_stream_id);
	}
	return HKCELL_ERR_EINVAL;
}

/* Pure-C sysctl parent mutability planner (shared by kernel & host tests).
 * Prevents r1362/r1363/r1375/r1376 crash: XNU 24C69 _sysctl__kern_hakios_children
 * lives in read-only __DATA_CONST (maxprot=1) with NO OID_MUTABLE_ANCHOR! */
enum hkcell_sysctl_plan
hakios_cell_kbridge_plan_sysctl(bool kern_mutable, bool hakios_exists,
				bool hakios_mutable, bool cell_exists,
				bool cell_mutable, bool flat_exists,
				bool flat_mutable)
{
	if (!kern_mutable) {
		return HKCELL_SYSCTL_PLAN_SKIP;
	}
	if (!hakios_exists) {
		return HKCELL_SYSCTL_PLAN_CREATE_HAKIOS_AND_CELL;
	}
	if (hakios_mutable) {
		if (!cell_exists || cell_mutable) {
			return HKCELL_SYSCTL_PLAN_REUSE_MUTABLE_HAKIOS;
		}
		/* Pre-existing kern.hakios.cellular is immutable: fall back safely. */
	}
	if (!flat_exists || flat_mutable) {
		return HKCELL_SYSCTL_PLAN_FLAT_KERN_NODE;
	}
	return HKCELL_SYSCTL_PLAN_SKIP;
}

/* =========================================================================
 * XNU Kernel /dev/hakios_cellular & Dynamic Sysctl Bridge
 * (Zero __init_entry_set, zero __sysctl_set, OID_MUTABLE_ANCHOR verified,
 *  ZERO writes to __DATA_CONST _sysctl__kern_hakios_children!)
 * ========================================================================= */
#ifndef VENICE_IPA_HOST_TEST

#if defined(__has_feature) && __has_feature(ptrauth_calls)
#include <ptrauth.h>
#define HK_PTRAUTH_SIGNED_PTR(disc) \
	__ptrauth(ptrauth_key_process_independent_data, 1, ptrauth_string_discriminator(disc))
#else
#define HK_PTRAUTH_SIGNED_PTR(disc)
#endif

typedef uint32_t hk_dev_t;
typedef uint64_t hk_user_addr_t;
struct proc;
struct uio;
struct tty;
struct buf;
struct sysctl_oid;
struct sysctl_oid_list;

struct sysctl_req {
	struct proc    *p;
	int             lock;
	hk_user_addr_t  oldptr;
	size_t          oldlen;
	size_t          oldidx;
	int           (*oldfunc)(struct sysctl_req *, const void *, size_t);
	hk_user_addr_t  newptr;
	size_t          newlen;
	size_t          newidx;
	int           (*newfunc)(struct sysctl_req *, void *, size_t);
};

struct sysctl_oid {
	struct sysctl_oid_list * HK_PTRAUTH_SIGNED_PTR("sysctl_oid.oid_parent") oid_parent;
	struct { struct sysctl_oid *sle_next; } oid_link;
	int             oid_number;
	int             oid_kind;
	void           *oid_arg1;
	int             oid_arg2;
	const char     *oid_name;
	int           (*oid_handler)(struct sysctl_oid *, void *, int, struct sysctl_req *);
	const char     *oid_fmt;
	const char     *oid_descr;
	int             oid_version;
	int             oid_refcnt;
};

struct sysctl_oid_list {
	struct sysctl_oid *slh_first;
};

struct hk_cdevsw {
	int  (*d_open)(hk_dev_t dev, int flags, int devtype, struct proc *p);
	int  (*d_close)(hk_dev_t dev, int flags, int devtype, struct proc *p);
	int  (*d_read)(hk_dev_t dev, struct uio *uio, int ioflag);
	int  (*d_write)(hk_dev_t dev, struct uio *uio, int ioflag);
	int  (*d_ioctl)(hk_dev_t dev, unsigned long cmd, char *data, int fflag, struct proc *p);
	int  (*d_stop)(struct tty *tp, int rw);
	int  (*d_reset)(int uban);
	struct tty **d_ttys;
	int  (*d_select)(hk_dev_t dev, int which, void *wql, struct proc *p);
	int  (*d_mmap)(void);
	void (*d_strategy)(struct buf *bp);
	int  (*d_reserved_1)(void);
	int  (*d_reserved_2)(void);
	int  d_type;
};

#define HK_OID_AUTO             (-1)
#define HK_OID_MUTABLE_ANCHOR   (-2147483647 - 1)
#define HK_SYSCTL_OID_VERSION   1
#define HK_CTLTYPE_MASK         0x0f
#define HK_CTLTYPE_NODE         1
#define HK_CTLTYPE_INT          2
#define HK_CTLTYPE_OPAQUE       5
#define HK_CTLFLAG_RD           ((int)0x80000000u)
#define HK_CTLFLAG_WR           0x40000000
#define HK_CTLFLAG_RW           (HK_CTLFLAG_RD | HK_CTLFLAG_WR)
#define HK_CTLFLAG_LOCKED       0x00800000
#define HK_CTLFLAG_OID2         0x00400000

#define HK_DEVFS_CHAR           0
#define HK_MAKEDEV(maj, min)    ((hk_dev_t)(((uint32_t)(maj) << 24) | ((uint32_t)(min))))

/* Darwin XNU errno codes (verified against bsd/sys/errno.h) */
#define HK_DARWIN_EPERM         1
#define HK_DARWIN_ENOENT        2
#define HK_DARWIN_ENXIO         6
#define HK_DARWIN_EBUSY         16
#define HK_DARWIN_ENODEV        19
#define HK_DARWIN_EINVAL        22
#define HK_DARWIN_ENOTTY        25
#define HK_DARWIN_ENOSPC        28
#define HK_DARWIN_EROFS         30
#define HK_DARWIN_EBADMSG       94
#define HK_DARWIN_EPROTO        100
#define HK_DARWIN_EOPNOTSUPP    102

extern struct sysctl_oid_list sysctl__kern_children;
extern void  sysctl_register_oid(struct sysctl_oid *oidp);
extern void  sysctl_unregister_oid(struct sysctl_oid *oidp);
extern int   sysctl_io_number(struct sysctl_req *req, long long bigValue,
			      size_t valueSize, void *pValue, int *changed);
extern int   sysctl_io_opaque(struct sysctl_req *req, void *pValue,
			      size_t valueSize, int *changed);
extern int   cdevsw_add(int index, const struct hk_cdevsw *csw);
extern int   cdevsw_remove(int index, const struct hk_cdevsw *csw);
extern void *devfs_make_node(hk_dev_t dev, int chrblk, uint32_t uid, uint32_t gid,
			     int perms, const char *fmt, ...) __attribute__((format(printf, 6, 7)));
extern void  devfs_remove(void *handle);
extern int   enodev(void);
extern void  enodev_strat(void);
extern int   seltrue(hk_dev_t dev, int which, void *wql, struct proc *p);
extern void *lck_grp_alloc_init(const char *grp_name, void *attr);
extern void  lck_grp_free(void *grp);
extern void *lck_mtx_alloc_init(void *grp, void *attr);
extern void  lck_mtx_free(void *lck, void *grp);
extern void  lck_mtx_lock(void *lck);
extern void  lck_mtx_unlock(void *lck);
extern void  hakios_tl(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Dynamically allocated lock (matches keybag_bio_bridge / fod_qbt_bridge and avoids
 * hard-coding sizeof(lck_mtx_t)). */
static void    *g_kcell_lck_grp;
static void    *g_kcell_lck_mtx;
static bool     g_kcell_lock_ready;
static bool     g_kcell_starting;

static struct hkcell_kbridge_state g_kcell_state;
static int   g_kcell_major = -1;
static void *g_kcell_dev_node;

/* Dynamic sysctl node lists & OIDs (zero __sysctl_set / zero __init_entry_set) */
static struct sysctl_oid_list g_kcell_hakios_children;
static struct sysctl_oid_list g_kcell_cellular_children;
static bool g_kcell_owns_hakios_node;
static bool g_kcell_owns_cellular_node;
static bool g_kcell_owns_leaf_oids;
static bool g_kcell_sysctl_flat_root;

static struct sysctl_oid g_oid_hakios_node;
static struct sysctl_oid g_oid_cellular_node;
static struct sysctl_oid g_oid_snapshot;
static struct sysctl_oid g_oid_ims_pdn;
static struct sysctl_oid g_oid_data_enabled;
static struct sysctl_oid g_oid_airplane_mode;

static int
kcell_rc_to_darwin_errno(int rc)
{
	if (rc == 0) {
		return 0;
	}
	switch (rc) {
	case HKCELL_ERR_ENOENT:     return HK_DARWIN_ENOENT;
	case HKCELL_ERR_ENODEV:     return HK_DARWIN_ENODEV;
	case HKCELL_ERR_EINVAL:     return HK_DARWIN_EINVAL;
	case HKCELL_ERR_ENOSPC:     return HK_DARWIN_ENOSPC;
	case HKCELL_ERR_EROFS:      return HK_DARWIN_EROFS;
	case HKCELL_ERR_EPROTO:     return HK_DARWIN_EPROTO;
	case HKCELL_ERR_EBADMSG:    return HK_DARWIN_EBADMSG;
	case HKCELL_ERR_EOPNOTSUPP: return HK_DARWIN_EOPNOTSUPP;
	default:                    return HK_DARWIN_ENODEV;
	}
}

static void
kcell_lock(void)
{
	if (g_kcell_lock_ready && g_kcell_lck_mtx != NULL) {
		lck_mtx_lock(g_kcell_lck_mtx);
	}
}

static void
kcell_unlock(void)
{
	if (g_kcell_lock_ready && g_kcell_lck_mtx != NULL) {
		lck_mtx_unlock(g_kcell_lck_mtx);
	}
}

static int
kcell_dev_open(hk_dev_t dev, int flags, int devtype, struct proc *p)
{
	(void)dev;
	(void)flags;
	(void)devtype;
	(void)p;
	kcell_lock();
	if (!g_kcell_state.initialized) {
		kcell_unlock();
		return HK_DARWIN_ENXIO;
	}
	g_kcell_state.open_count++;
	g_kcell_state.stats.dev_opens++;
	kcell_unlock();
	return 0;
}

static int
kcell_dev_close(hk_dev_t dev, int flags, int devtype, struct proc *p)
{
	(void)dev;
	(void)flags;
	(void)devtype;
	(void)p;
	kcell_lock();
	if (g_kcell_state.open_count > 0u) {
		g_kcell_state.open_count--;
	}
	g_kcell_state.stats.dev_closes++;
	kcell_unlock();
	return 0;
}

static int
kcell_dev_ioctl(hk_dev_t dev, unsigned long cmd, char *data, int fflag, struct proc *p)
{
	int rc;

	(void)dev;
	(void)fflag;
	(void)p;
	if (cmd != HKCELL_IOR_SNAPSHOT &&
	    cmd != HKCELL_IOW_CTRL &&
	    cmd != HKCELL_IOR_IMS_PDN &&
	    cmd != HKCELL_IOW_VOLTE) {
		return HK_DARWIN_ENOTTY;
	}
	kcell_lock();
	rc = hakios_cell_kbridge_ioctl(&g_kcell_state, cmd, (void *)data);
	kcell_unlock();
	return kcell_rc_to_darwin_errno(rc);
}

static const struct hk_cdevsw k_kcell_cdevsw = {
	.d_open       = kcell_dev_open,
	.d_close      = kcell_dev_close,
	.d_read       = (int (*)(hk_dev_t, struct uio *, int))(void *)enodev,
	.d_write      = (int (*)(hk_dev_t, struct uio *, int))(void *)enodev,
	.d_ioctl      = kcell_dev_ioctl,
	.d_stop       = (int (*)(struct tty *, int))(void *)enodev,
	.d_reset      = (int (*)(int))(void *)enodev,
	.d_ttys       = NULL,
	.d_select     = seltrue,
	.d_mmap       = enodev,
	.d_strategy   = (void (*)(struct buf *))(void *)enodev_strat,
	.d_reserved_1 = enodev,
	.d_reserved_2 = enodev,
	.d_type       = 0,
};

/* ---- Dynamic sysctl handlers (kern.hakios.cellular.*) ---- */
static int
kcell_sysctl_snapshot(struct sysctl_oid *oidp, void *arg1, int arg2,
		      struct sysctl_req *req)
{
	struct hkcell_kioctl_snapshot snap;
	int rc;

	(void)oidp;
	(void)arg1;
	(void)arg2;
	if (req->newptr != 0u) {
		return HK_DARWIN_EPERM;
	}
	kcell_lock();
	g_kcell_state.stats.sysctl_reads++;
	rc = hakios_cell_kbridge_read_snapshot(&g_kcell_state, &snap);
	kcell_unlock();
	if (rc != 0) {
		return kcell_rc_to_darwin_errno(rc);
	}
	return sysctl_io_opaque(req, &snap, sizeof(snap), NULL);
}

static int
kcell_sysctl_ims_pdn(struct sysctl_oid *oidp, void *arg1, int arg2,
		     struct sysctl_req *req)
{
	struct hkcell_kioctl_ims_pdn ims;
	int rc;

	(void)oidp;
	(void)arg1;
	(void)arg2;
	if (req->newptr != 0u) {
		return HK_DARWIN_EPERM;
	}
	kcell_lock();
	g_kcell_state.stats.sysctl_reads++;
	rc = hakios_cell_kbridge_read_ims_pdn(&g_kcell_state, &ims);
	kcell_unlock();
	if (rc != 0) {
		return kcell_rc_to_darwin_errno(rc);
	}
	return sysctl_io_opaque(req, &ims, sizeof(ims), NULL);
}

static int
kcell_sysctl_data_enabled(struct sysctl_oid *oidp, void *arg1, int arg2,
			  struct sysctl_req *req)
{
	int cur = 0;
	int val = 0;
	int changed = 0;
	int err;

	(void)oidp;
	(void)arg1;
	(void)arg2;
	kcell_lock();
	g_kcell_state.stats.sysctl_reads++;
	cur = g_kcell_state.data_enabled ? 1 : 0;
	kcell_unlock();

	val = cur;
	err = sysctl_io_number(req, cur, sizeof(int), &val, &changed);
	if (err != 0 || changed == 0) {
		return err;
	}
	if (val != 0 && val != 1) {
		return HK_DARWIN_EINVAL;
	}
	kcell_lock();
	g_kcell_state.stats.sysctl_writes++;
	err = kcell_rc_to_darwin_errno(
		hakios_cell_kbridge_set_data_enabled(&g_kcell_state, val != 0));
	kcell_unlock();
	return err;
}

static int
kcell_sysctl_airplane_mode(struct sysctl_oid *oidp, void *arg1, int arg2,
			   struct sysctl_req *req)
{
	int cur = 0;
	int val = 0;
	int changed = 0;
	int err;

	(void)oidp;
	(void)arg1;
	(void)arg2;
	kcell_lock();
	g_kcell_state.stats.sysctl_reads++;
	cur = g_kcell_state.airplane_mode ? 1 : 0;
	kcell_unlock();

	val = cur;
	err = sysctl_io_number(req, cur, sizeof(int), &val, &changed);
	if (err != 0 || changed == 0) {
		return err;
	}
	if (val != 0 && val != 1) {
		return HK_DARWIN_EINVAL;
	}
	kcell_lock();
	g_kcell_state.stats.sysctl_writes++;
	err = kcell_rc_to_darwin_errno(
		hakios_cell_kbridge_set_airplane_mode(&g_kcell_state, val != 0));
	kcell_unlock();
	return err;
}

static struct sysctl_oid *
kcell_find_child_node(struct sysctl_oid_list *list, const char *name)
{
	struct sysctl_oid *p;
	struct sysctl_oid_list *rw_list = NULL;

	if (list == NULL || name == NULL) {
		return NULL;
	}
	p = list->slh_first;
	if (p != NULL && p->oid_number == HK_OID_MUTABLE_ANCHOR) {
		rw_list = (struct sysctl_oid_list *)p->oid_arg1;
	}
	for (p = list->slh_first; p != NULL; p = p->oid_link.sle_next) {
		if (p->oid_name != NULL &&
		    (p->oid_kind & HK_CTLTYPE_MASK) == HK_CTLTYPE_NODE &&
		    p->oid_handler == NULL &&
		    kcell_streq(p->oid_name, name)) {
			return p;
		}
	}
	if (rw_list != NULL) {
		for (p = rw_list->slh_first; p != NULL; p = p->oid_link.sle_next) {
			if (p->oid_name != NULL &&
			    (p->oid_kind & HK_CTLTYPE_MASK) == HK_CTLTYPE_NODE &&
			    p->oid_handler == NULL &&
			    kcell_streq(p->oid_name, name)) {
				return p;
			}
		}
	}
	return NULL;
}

static bool
kcell_list_is_mutable(const struct sysctl_oid_list *list)
{
	const struct sysctl_oid *first;

	if (list == NULL) {
		return false;
	}
	first = list->slh_first;
	return (first != NULL &&
		first->oid_number == HK_OID_MUTABLE_ANCHOR &&
		first->oid_arg1 != NULL);
}

static void
kcell_init_oid(struct sysctl_oid *oid, struct sysctl_oid_list *parent,
	       int kind, void *arg1, const char *name,
	       int (*handler)(struct sysctl_oid *, void *, int, struct sysctl_req *),
	       const char *fmt, const char *descr)
{
	kcell_memzero(oid, sizeof(*oid));
	oid->oid_parent  = parent;
	oid->oid_number  = HK_OID_AUTO;
	oid->oid_kind    = kind | HK_CTLFLAG_LOCKED | HK_CTLFLAG_OID2;
	oid->oid_arg1    = arg1;
	oid->oid_arg2    = 0;
	oid->oid_name    = name;
	oid->oid_handler = handler;
	oid->oid_fmt     = fmt;
	oid->oid_descr   = descr;
	oid->oid_version = HK_SYSCTL_OID_VERSION;
	oid->oid_refcnt  = 0;
}

static void
kcell_register_sysctls_once(void)
{
	struct sysctl_oid *hakios_node = NULL;
	struct sysctl_oid *cell_node = NULL;
	struct sysctl_oid *flat_node = NULL;
	struct sysctl_oid_list *hakios_list = NULL;
	struct sysctl_oid_list *cell_list = NULL;
	struct sysctl_oid_list *flat_list = NULL;
	bool kern_mut, hakios_mut = false, cell_mut = false, flat_mut = false;
	enum hkcell_sysctl_plan plan;

	if (g_kcell_state.sysctls_registered) {
		return;
	}
	kern_mut = kcell_list_is_mutable(&sysctl__kern_children);
	if (kern_mut) {
		hakios_node = kcell_find_child_node(&sysctl__kern_children, "hakios");
		if (hakios_node != NULL && hakios_node->oid_arg1 != NULL) {
			hakios_list = (struct sysctl_oid_list *)hakios_node->oid_arg1;
			hakios_mut = kcell_list_is_mutable(hakios_list);
			if (hakios_mut) {
				cell_node = kcell_find_child_node(hakios_list, "cellular");
				if (cell_node != NULL && cell_node->oid_arg1 != NULL) {
					cell_list = (struct sysctl_oid_list *)cell_node->oid_arg1;
					cell_mut = kcell_list_is_mutable(cell_list);
				}
			}
		}
		flat_node = kcell_find_child_node(&sysctl__kern_children, "hakios_cellular");
		if (flat_node != NULL && flat_node->oid_arg1 != NULL) {
			flat_list = (struct sysctl_oid_list *)flat_node->oid_arg1;
			flat_mut = kcell_list_is_mutable(flat_list);
		}
	}

	plan = hakios_cell_kbridge_plan_sysctl(kern_mut,
					       hakios_node != NULL, hakios_mut,
					       cell_node != NULL, cell_mut,
					       flat_node != NULL, flat_mut);
	if (plan == HKCELL_SYSCTL_PLAN_SKIP) {
		hakios_tl("VENICE-CELL-KBRIDGE: sysctl skipped (kern_mut=%u hakios_mut=%u)\n",
			  kern_mut ? 1u : 0u, hakios_mut ? 1u : 0u);
		return;
	}

	if (plan == HKCELL_SYSCTL_PLAN_CREATE_HAKIOS_AND_CELL) {
		g_kcell_hakios_children.slh_first = NULL;
		kcell_init_oid(&g_oid_hakios_node, &sysctl__kern_children,
			       HK_CTLTYPE_NODE | HK_CTLFLAG_RW,
			       &g_kcell_hakios_children, "hakios", NULL, "N",
			       "HakiOS dynamic subsystem sysctl node");
		sysctl_register_oid(&g_oid_hakios_node);
		g_kcell_owns_hakios_node = true;
		hakios_list = &g_kcell_hakios_children;

		g_kcell_cellular_children.slh_first = NULL;
		kcell_init_oid(&g_oid_cellular_node, hakios_list,
			       HK_CTLTYPE_NODE | HK_CTLFLAG_RW,
			       &g_kcell_cellular_children, "cellular", NULL, "N",
			       "HakiOS cellular telemetry and policy controls");
		sysctl_register_oid(&g_oid_cellular_node);
		g_kcell_owns_cellular_node = true;
		cell_list = &g_kcell_cellular_children;
		g_kcell_sysctl_flat_root = false;
	} else if (plan == HKCELL_SYSCTL_PLAN_REUSE_MUTABLE_HAKIOS) {
		if (cell_node != NULL && cell_list != NULL) {
			/* Reusing an already-mutable kern.hakios.cellular list. */
		} else {
			g_kcell_cellular_children.slh_first = NULL;
			kcell_init_oid(&g_oid_cellular_node, hakios_list,
				       HK_CTLTYPE_NODE | HK_CTLFLAG_RW,
				       &g_kcell_cellular_children, "cellular", NULL, "N",
				       "HakiOS cellular telemetry and policy controls");
			sysctl_register_oid(&g_oid_cellular_node);
			g_kcell_owns_cellular_node = true;
			cell_list = &g_kcell_cellular_children;
		}
		g_kcell_sysctl_flat_root = false;
	} else {
		/* HKCELL_SYSCTL_PLAN_FLAT_KERN_NODE:
		 * XNU 24C69 static _sysctl__kern_hakios_children lives in read-only
		 * __DATA_CONST (maxprot=1, no OID_MUTABLE_ANCHOR). Register writable
		 * kern.hakios_cellular.* directly under mutable _sysctl__kern_children
		 * (matching loader_return.c). */
		if (flat_node != NULL && flat_list != NULL) {
			cell_list = flat_list;
		} else {
			g_kcell_cellular_children.slh_first = NULL;
			kcell_init_oid(&g_oid_cellular_node, &sysctl__kern_children,
				       HK_CTLTYPE_NODE | HK_CTLFLAG_RW,
				       &g_kcell_cellular_children, "hakios_cellular", NULL, "N",
				       "HakiOS cellular telemetry and policy controls");
			sysctl_register_oid(&g_oid_cellular_node);
			g_kcell_owns_cellular_node = true;
			cell_list = &g_kcell_cellular_children;
		}
		g_kcell_sysctl_flat_root = true;
	}

	kcell_init_oid(&g_oid_snapshot, cell_list,
		       HK_CTLTYPE_OPAQUE | HK_CTLFLAG_RD, NULL,
		       "snapshot", kcell_sysctl_snapshot, "S",
		       "HakiosCellular v5 binary snapshot (fails closed ENODEV when off)");
	kcell_init_oid(&g_oid_ims_pdn, cell_list,
		       HK_CTLTYPE_OPAQUE | HK_CTLFLAG_RD, NULL,
		       "ims_pdn", kcell_sysctl_ims_pdn, "S",
		       "HakiosCellular v5 IMS PDN state (fails closed ENODEV when off)");
	kcell_init_oid(&g_oid_data_enabled, cell_list,
		       HK_CTLTYPE_INT | HK_CTLFLAG_RW, NULL,
		       "data_enabled", kcell_sysctl_data_enabled, "I",
		       "Cellular data enabled flag (0 or 1)");
	kcell_init_oid(&g_oid_airplane_mode, cell_list,
		       HK_CTLTYPE_INT | HK_CTLFLAG_RW, NULL,
		       "airplane_mode", kcell_sysctl_airplane_mode, "I",
		       "Cellular airplane mode flag (0 or 1)");

	sysctl_register_oid(&g_oid_snapshot);
	sysctl_register_oid(&g_oid_ims_pdn);
	sysctl_register_oid(&g_oid_data_enabled);
	sysctl_register_oid(&g_oid_airplane_mode);
	g_kcell_owns_leaf_oids = true;
	g_kcell_state.sysctls_registered = true;
}

static void
kcell_unregister_sysctls(void)
{
	if (g_kcell_owns_leaf_oids) {
		sysctl_unregister_oid(&g_oid_airplane_mode);
		sysctl_unregister_oid(&g_oid_data_enabled);
		sysctl_unregister_oid(&g_oid_ims_pdn);
		sysctl_unregister_oid(&g_oid_snapshot);
		g_kcell_owns_leaf_oids = false;
	}
	if (g_kcell_owns_cellular_node) {
		sysctl_unregister_oid(&g_oid_cellular_node);
		g_kcell_owns_cellular_node = false;
	}
	if (g_kcell_owns_hakios_node && g_kcell_hakios_children.slh_first == NULL) {
		sysctl_unregister_oid(&g_oid_hakios_node);
		g_kcell_owns_hakios_node = false;
	}
	g_kcell_sysctl_flat_root = false;
	g_kcell_state.sysctls_registered = false;
}

int
hakios_cellular_kbridge_start(uint32_t boot_cellular)
{
	int major;
	void *node;

	if (boot_cellular == 0u) {
		/* Default boot: 100% inert (zero devfs, zero sysctl, zero allocs, zero logs). */
		return 0;
	}
	if (!g_kcell_lock_ready) {
		void *grp = lck_grp_alloc_init("hakios-cellular", NULL);
		void *mtx;
		if (grp == NULL) {
			return HKCELL_ERR_ENODEV;
		}
		mtx = lck_mtx_alloc_init(grp, NULL);
		if (mtx == NULL) {
			lck_grp_free(grp);
			return HKCELL_ERR_ENODEV;
		}
		g_kcell_lck_grp = grp;
		g_kcell_lck_mtx = mtx;
		g_kcell_lock_ready = true;
	}

	kcell_lock();
	if (g_kcell_state.dev_registered) {
		g_kcell_state.boot_cellular = boot_cellular;
		kcell_unlock();
		return 0;
	}
	if (g_kcell_starting) {
		kcell_unlock();
		return 0;
	}
	g_kcell_starting = true;
	hakios_cell_kbridge_init(&g_kcell_state, boot_cellular);
	kcell_unlock();

	/* Do NOT hold g_kcell_lck_mtx across cdevsw_add / devfs_make_node /
	 * sysctl_register_oid (matches keybag_bio_bridge & fod_qbt_bridge). */
	major = cdevsw_add(-1, &k_kcell_cdevsw);
	if (major < 0) {
		kcell_lock();
		g_kcell_state.initialized = false;
		g_kcell_starting = false;
		kcell_unlock();
		hakios_tl("VENICE-CELL-KBRIDGE: cdevsw_add failed\n");
		return HKCELL_ERR_ENODEV;
	}
	/* Root + _wireless (gid 25, HakiosCellular daemon) 0660 permissions;
	 * normal mobile apps (uid 501 / gid 501) remain completely blocked. */
	node = devfs_make_node(HK_MAKEDEV((uint32_t)major, 0u),
			       HK_DEVFS_CHAR, 0u, HKCELL_WIRELESS_GID, 0660,
			       "%s", HKCELL_DEV_NAME);
	if (node == NULL) {
		(void)cdevsw_remove(major, &k_kcell_cdevsw);
		kcell_lock();
		g_kcell_state.initialized = false;
		g_kcell_starting = false;
		kcell_unlock();
		hakios_tl("VENICE-CELL-KBRIDGE: devfs_make_node failed\n");
		return HKCELL_ERR_ENODEV;
	}

	kcell_lock();
	g_kcell_major = major;
	g_kcell_dev_node = node;
	g_kcell_state.dev_registered = true;
	kcell_unlock();

	kcell_register_sysctls_once();

	kcell_lock();
	g_kcell_starting = false;
	kcell_unlock();

	hakios_tl("VENICE-CELL-KBRIDGE: dev=/dev/%s sysctl=%u sysctl_root=%s cellular=%u ro_ufs=1\n",
		  HKCELL_DEV_NAME, g_kcell_state.sysctls_registered ? 1u : 0u,
		  g_kcell_state.sysctls_registered ?
			(g_kcell_sysctl_flat_root ? "kern.hakios_cellular" : "kern.hakios.cellular") :
			"none",
		  boot_cellular);
	return 0;
}

void
hakios_cellular_kbridge_stop(void)
{
	bool destroy_lock;
	void *node;
	int major;

	if (!g_kcell_lock_ready) {
		return;
	}
	kcell_unregister_sysctls();

	kcell_lock();
	node = g_kcell_dev_node;
	g_kcell_dev_node = NULL;
	major = g_kcell_major;
	g_kcell_major = -1;
	kcell_unlock();

	if (node != NULL) {
		devfs_remove(node);
	}
	if (major >= 0) {
		(void)cdevsw_remove(major, &k_kcell_cdevsw);
	}

	kcell_lock();
	hakios_cell_kbridge_clear_provider(&g_kcell_state);
	g_kcell_state.dev_registered = false;
	g_kcell_state.initialized = false;
	g_kcell_starting = false;
	destroy_lock = (g_kcell_state.open_count == 0u);
	kcell_unlock();
	/* Keep lock group alive if a descriptor is still open; otherwise clean up. */
	if (destroy_lock) {
		void *mtx = g_kcell_lck_mtx;
		void *grp = g_kcell_lck_grp;
		g_kcell_lock_ready = false;
		g_kcell_lck_mtx = NULL;
		g_kcell_lck_grp = NULL;
		if (mtx != NULL) {
			lck_mtx_free(mtx, grp);
		}
		if (grp != NULL) {
			lck_grp_free(grp);
		}
	}
}

int
hakios_cellular_kbridge_bind_provider(const struct hkcell_kbridge_provider *prov)
{
	int rc;
	if (!g_kcell_lock_ready) {
		return HKCELL_ERR_ENODEV;
	}
	kcell_lock();
	rc = hakios_cell_kbridge_set_provider(&g_kcell_state, prov);
	kcell_unlock();
	return rc;
}

void
hakios_cellular_kbridge_unbind_provider(void)
{
	if (!g_kcell_lock_ready) {
		return;
	}
	kcell_lock();
	hakios_cell_kbridge_clear_provider(&g_kcell_state);
	kcell_unlock();
}

int
hakios_cellular_kbridge_update_snapshot(const struct hkcell_kioctl_snapshot *snap)
{
	int rc;
	if (!g_kcell_lock_ready) {
		return HKCELL_ERR_ENODEV;
	}
	kcell_lock();
	rc = hakios_cell_kbridge_publish_snapshot(&g_kcell_state, snap);
	kcell_unlock();
	return rc;
}

int
hakios_cellular_kbridge_update_ims_pdn(const struct hkcell_kioctl_ims_pdn *ims)
{
	int rc;
	if (!g_kcell_lock_ready) {
		return HKCELL_ERR_ENODEV;
	}
	kcell_lock();
	rc = hakios_cell_kbridge_publish_ims_pdn(&g_kcell_state, ims);
	kcell_unlock();
	return rc;
}

void
hakios_cellular_kbridge_invalidate_telemetry(void)
{
	if (!g_kcell_lock_ready) {
		return;
	}
	kcell_lock();
	hakios_cell_kbridge_clear_telemetry(&g_kcell_state);
	kcell_unlock();
}

void
hakios_cellular_kbridge_get_stats(struct hkcell_kbridge_stats *out)
{
	if (out == NULL) {
		return;
	}
	if (!g_kcell_lock_ready) {
		kcell_memzero(out, sizeof(*out));
		return;
	}
	kcell_lock();
	*out = g_kcell_state.stats;
	kcell_unlock();
}

#endif /* !VENICE_IPA_HOST_TEST */
