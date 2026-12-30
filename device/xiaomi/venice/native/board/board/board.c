/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Which board this is (board/board.h): the row of the generated table whose name the loader put in
 * /chosen/darwin-board. Also as sysctls, for user space and for a person at a shell:
 *
 *   hw.board.name          the package's name; "unknown" when the loader named none or the table has not got it
 *   hw.board.soc           "sm7350"
 *   hw.board.description   "Maker Model"
 *   hw.board.features      "cpufreq-epss ddr-rpmh ..."
 *
 * board-dt-v3: On Venice (SM8950), synthesizes authoritative D93AP IODeviceTree nodes:
 *   - /product/audio: 17 verified non-syscfg u32 properties (acoustic-id=8016, channel masks=15,
 *     supports-auto-mic-mode, supports-spatial-audio-capture, etc.) eliminating audiomxd
 *     EDTUtilsImpl.h:46 std::logic_error exceptions.
 *   - /product: non-destructive missing-only fill of stock D93AP metadata (island-notch-location=144,
 *     artwork-device-subtype=2622, product-name="iPhone 16 Pro", etc.) read by MobileGestaltHelper.
 *   - /chosen: non-destructive missing-only fill of non-sensitive D93AP metadata (never overwriting
 *     darwin-board, boot-args, memory-map, random-seed, or loader-populated fields).
 */
#include <libkern/libkern.h>
#include <machine/machine_routines.h>
#include <pexpert/device_tree.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

#include "kernel.h"
#include "board.h"
#include "board_table.h"
#include "product_audio_dt.h"

static const struct hakios_board *found;
static bool looked;

/*
 * Is this the board the loader named (/chosen/darwin-board, a string with its end)? The name is the
 * loader's word and nothing else is: a board is never inferred from hw.machine, which is an iPhone's
 * for Darwin's sake, and a machine whose loader named none is no board at all -- which is not permission
 * to touch anything of a phone.
 */
static bool
loader_named(const char *name)
{
	DTEntry chosen;
	const void *value;
	unsigned int size;
	size_t length = strlen(name) + 1;

	return SecureDTLookupEntry(NULL, "/chosen", &chosen) == kSuccess &&
	       SecureDTGetProperty(chosen, "darwin-board", &value, &size) == kSuccess &&
	       size == length && memcmp(value, name, length) == 0;
}

const struct hakios_board *
hakios_board(void)
{
	if (!looked) {
		/* (twice at once finds the same row twice: nothing to guard) */
		for (unsigned i = 0; i < hakios_board_count; i++) {
			if (loader_named(hakios_boards[i].name)) {
				found = &hakios_boards[i];
				break;
			}
		}
		looked = true;
	}
	return found;
}

bool
hakios_board_has(uint32_t feature)
{
	const struct hakios_board *board = hakios_board();

	return board != NULL && (board->features & feature) != 0;
}

unsigned
hakios_board_cpu_groups(void)
{
	const struct hakios_board *board = hakios_board();
	unsigned groups = 0;

	while (board != NULL && groups < HAKIOS_CPU_GROUPS && board->cpufreq.domain_cores[groups] != 0) {
		groups++;
	}
	return groups;
}

int
hakios_board_cpu_group_of(unsigned core)
{
	const struct hakios_board *board = hakios_board();
	unsigned first = 0;

	for (unsigned group = 0; board != NULL && group < HAKIOS_CPU_GROUPS && board->cpufreq.domain_cores[group] != 0; group++) {
		if (core < first + board->cpufreq.domain_cores[group]) {
			return (int)group;
		}
		first += board->cpufreq.domain_cores[group];
	}
	return -1;
}

/* "cpufreq-epss ddr-rpmh", or "" */
static void
features_text(const struct hakios_board *board, char *text, size_t size)
{
	size_t at = 0;

	text[0] = 0;
	for (unsigned bit = 0; board != NULL && bit < hakios_feature_count; bit++) {
		if (board->features & (1u << bit)) {
			at += (size_t)snprintf(text + at, size - at, "%s%s", at ? " " : "", hakios_feature_names[bit]);
			if (at >= size) {
				break;
			}
		}
	}
}

static void
board_log_line(const char *line)
{
	for (const char *c = line; *c != 0; c++) {
		loader_log_putc(*c);
	}
	if (ml_get_interrupts_enabled()) {
		printf("%s", line);
	}
}

/*
 * Inject IODeviceTree:/product/audio using exact non-virtual IOKit C++ exports verified in
 * std-pac-24c69-d93ap-v265/mach.development.bcm2837.unstripped.
 */
#ifdef HAKIOS_BOARD_DT_TEST
extern const void *gIODTPlane;
extern void *os_alloc_class(const char *name);
extern void *os_dict_with_cap(unsigned int cap);
extern bool ioreg_init_dict(void *entry, void *dict);
extern void ioreg_set_name(void *entry, const char *name, const void *plane);
extern bool ioreg_set_prop_bytes(void *entry, const char *key, void *bytes, unsigned int len);
extern const void *ioreg_get_prop_cstr(const void *entry, const char *key);
extern bool ioreg_attach_parent(void *entry, void *parent, const void *plane);
extern void *ioreg_from_path(const char *path, const void *plane, char *resid, int *resid_len, void *from);
extern void os_obj_release(const void *obj);
#else
extern const void *gIODTPlane;
extern void *os_alloc_class(const char *name) __asm__("__ZN11OSMetaClass18allocClassWithNameEPKc");
extern void *os_dict_with_cap(unsigned int cap) __asm__("__ZN12OSDictionary12withCapacityEj");
extern bool ioreg_init_dict(void *entry, void *dict) __asm__("__ZN15IORegistryEntry4initEP12OSDictionary");
extern void ioreg_set_name(void *entry, const char *name, const void *plane) __asm__("__ZN15IORegistryEntry7setNameEPKcPK15IORegistryPlane");
extern bool ioreg_set_prop_bytes(void *entry, const char *key, void *bytes, unsigned int len) __asm__("__ZN15IORegistryEntry11setPropertyEPKcPvj");
extern const void *ioreg_get_prop_cstr(const void *entry, const char *key) __asm__("__ZNK15IORegistryEntry11getPropertyEPKc");
extern bool ioreg_attach_parent(void *entry, void *parent, const void *plane) __asm__("__ZN15IORegistryEntry14attachToParentEPS_PK15IORegistryPlane");
extern void *ioreg_from_path(const char *path, const void *plane, char *resid, int *resid_len, void *from) __asm__("__ZN15IORegistryEntry8fromPathEPKcPK15IORegistryPlanePcPiPS_");
extern void os_obj_release(const void *obj) __asm__("__ZNK8OSObject7releaseEv");
#endif

static void *
board_dt_make_entry(const char *name, unsigned int cap)
{
	void *entry = os_alloc_class("IORegistryEntry");
	if (entry == NULL) {
		return NULL;
	}
	void *dict = os_dict_with_cap(cap);
	if (dict == NULL) {
		os_obj_release(entry);
		return NULL;
	}
	bool ok = ioreg_init_dict(entry, dict);
	os_obj_release(dict); /* init() retains dict on success */
	if (!ok) {
		os_obj_release(entry);
		return NULL;
	}
	ioreg_set_name(entry, name, gIODTPlane);
	return entry;
}

static void
board_dt_fill_missing_u32(void *entry, const struct hakios_dt_u32_prop *props,
    unsigned int count, unsigned int *added_out, unsigned int *kept_out)
{
	unsigned int added = 0u, kept = 0u;
	for (unsigned int i = 0u; i < count; i++) {
		if (ioreg_get_prop_cstr(entry, props[i].name) != NULL) {
			kept++;
			continue;
		}
		uint32_t val = props[i].value;
		if (ioreg_set_prop_bytes(entry, props[i].name, &val, (unsigned int)sizeof(val))) {
			added++;
		}
	}
	if (added_out != NULL) *added_out = added;
	if (kept_out != NULL) *kept_out = kept;
}

static void
board_dt_fill_missing_str(void *entry, const struct hakios_dt_str_prop *props,
    unsigned int count, unsigned int *added_out, unsigned int *kept_out)
{
	unsigned int added = 0u, kept = 0u;
	for (unsigned int i = 0u; i < count; i++) {
		if (ioreg_get_prop_cstr(entry, props[i].name) != NULL) {
			kept++;
			continue;
		}
		char buf[64];
		size_t len = strlen(props[i].value);
		if (len >= sizeof(buf)) {
			continue;
		}
		memcpy(buf, props[i].value, len + 1u);
		if (ioreg_set_prop_bytes(entry, props[i].name, buf, (unsigned int)(len + 1u))) {
			added++;
		}
	}
	if (added_out != NULL) *added_out = added;
	if (kept_out != NULL) *kept_out = kept;
}

static void
board_dt_inject_d93ap_nodes(const struct hakios_board *board)
{
	uint32_t en_audio = 1u, en_product = 1u, en_chosen = 1u;
	char msg[192];

	if (board == NULL || strcmp(board->name, "venice") != 0) {
		return;
	}
	PE_parse_boot_argn("board_dt_audio", &en_audio, sizeof(en_audio));
	PE_parse_boot_argn("board_dt_product", &en_product, sizeof(en_product));
	PE_parse_boot_argn("board_dt_chosen", &en_chosen, sizeof(en_chosen));

	if (gIODTPlane == NULL) {
		board_log_line("board: dt-v3: skip (gIODTPlane is NULL)\n");
		return;
	}

	/* 1. /product (find or create) + missing-only D93AP metadata fill */
	bool created_parent = false;
	void *product = NULL;
	if (en_audio != 0u || en_product != 0u) {
		product = ioreg_from_path("/product", gIODTPlane, NULL, NULL, NULL);
		if (product == NULL) {
			void *root = ioreg_from_path("/", gIODTPlane, NULL, NULL, NULL);
			if (root == NULL) {
				board_log_line("board: dt-v3: skip /product (IODeviceTree:/ not found)\n");
			} else {
				product = board_dt_make_entry("product", 16u);
				if (product == NULL) {
					os_obj_release(root);
					board_log_line("board: dt-v3: alloc /product failed\n");
				} else {
					char pname[] = "product";
					(void)ioreg_set_prop_bytes(product, "name", pname, (unsigned int)sizeof(pname));
					bool attached = ioreg_attach_parent(product, root, gIODTPlane);
					os_obj_release(root);
					if (!attached) {
						os_obj_release(product);
						product = NULL;
						board_log_line("board: dt-v3: attach /product failed\n");
					} else {
						created_parent = true;
					}
				}
			}
		}
		if (product != NULL && en_product != 0u) {
			unsigned int au = 0u, ku = 0u, as = 0u, ks = 0u;
			board_dt_fill_missing_u32(product, k_hakios_product_u32_props,
			    (unsigned int)(sizeof(k_hakios_product_u32_props) / sizeof(k_hakios_product_u32_props[0])),
			    &au, &ku);
			board_dt_fill_missing_str(product, k_hakios_product_str_props,
			    (unsigned int)(sizeof(k_hakios_product_str_props) / sizeof(k_hakios_product_str_props[0])),
			    &as, &ks);
			snprintf(msg, sizeof(msg),
			    "board: dt-product: %s (%s, added=%u kept=%u)\n",
			    HAKIOS_PRODUCT_DT_PATH, created_parent ? "created" : "existing",
			    au + as, ku + ks);
			board_log_line(msg);
		}
	}

	/* 2. /product/audio (create if missing, otherwise fill missing properties only) */
	if (en_audio == 0u) {
		board_log_line("board: dt-audio: disabled by boot-arg board_dt_audio=0\n");
	} else if (product != NULL) {
		unsigned int total_props = (unsigned int)(sizeof(k_hakios_product_audio_u32_props) /
		    sizeof(k_hakios_product_audio_u32_props[0]));
		void *existing = ioreg_from_path("/product/audio", gIODTPlane, NULL, NULL, NULL);
		if (existing != NULL) {
			unsigned int added = 0u, kept = 0u;
			board_dt_fill_missing_u32(existing, k_hakios_product_audio_u32_props, total_props, &added, &kept);
			os_obj_release(existing);
			snprintf(msg, sizeof(msg),
			    "board: dt-audio: %s existing (added=%u kept=%u acoustic-id=%u)\n",
			    HAKIOS_PRODUCT_AUDIO_DT_PATH, added, kept, HAKIOS_PRODUCT_AUDIO_ACOUSTIC_ID);
			board_log_line(msg);
		} else {
			void *audio = board_dt_make_entry("audio", 24u);
			if (audio == NULL) {
				board_log_line("board: dt-audio: alloc /product/audio failed\n");
			} else {
				char aname[] = "audio";
				unsigned int props_ok = 0u;
				(void)ioreg_set_prop_bytes(audio, "name", aname, (unsigned int)sizeof(aname));
				board_dt_fill_missing_u32(audio, k_hakios_product_audio_u32_props,
				    total_props, &props_ok, NULL);
				bool attached = ioreg_attach_parent(audio, product, gIODTPlane);
				os_obj_release(audio);
				if (!attached) {
					board_log_line("board: dt-audio: attach /product/audio failed\n");
				} else {
					snprintf(msg, sizeof(msg),
					    "board: dt-audio: injected %s (props=%u/%u, acoustic-id=%u, parent=%s, v=3)\n",
					    HAKIOS_PRODUCT_AUDIO_DT_PATH, props_ok, total_props,
					    HAKIOS_PRODUCT_AUDIO_ACOUSTIC_ID, created_parent ? "created" : "existing");
					board_log_line(msg);
				}
			}
		}
	}
	if (product != NULL) {
		os_obj_release(product);
	}

	/* 3. /chosen (strictly non-destructive missing-only metadata fill) */
	if (en_chosen == 0u) {
		board_log_line("board: dt-chosen: disabled by boot-arg board_dt_chosen=0\n");
	} else {
		void *chosen = ioreg_from_path("/chosen", gIODTPlane, NULL, NULL, NULL);
		if (chosen == NULL) {
			board_log_line("board: dt-chosen: skip (IODeviceTree:/chosen not found)\n");
		} else {
			unsigned int au = 0u, ku = 0u, as = 0u, ks = 0u;
			board_dt_fill_missing_u32(chosen, k_hakios_chosen_u32_props,
			    (unsigned int)(sizeof(k_hakios_chosen_u32_props) / sizeof(k_hakios_chosen_u32_props[0])),
			    &au, &ku);
			board_dt_fill_missing_str(chosen, k_hakios_chosen_str_props,
			    (unsigned int)(sizeof(k_hakios_chosen_str_props) / sizeof(k_hakios_chosen_str_props[0])),
			    &as, &ks);
			os_obj_release(chosen);
			snprintf(msg, sizeof(msg),
			    "board: dt-chosen: %s verified (added=%u kept=%u)\n",
			    HAKIOS_CHOSEN_DT_PATH, au + as, ku + ks);
			board_log_line(msg);
		}
	}
}

void
hakios_board_init(void)
{
	const struct hakios_board *board = hakios_board();
	char features[HAKIOS_FEATURES_TEXT], line[160 + HAKIOS_FEATURES_TEXT];   /* (a board with every feature fits) */

	features_text(board, features, sizeof(features));
	if (board != NULL) {
		/* (the SoC only when it is named apart from the board: a package's soc.dtsi takes the board's name) */
		bool soc_of_its_own = strcmp(board->soc, board->name) != 0;

		snprintf(line, sizeof(line), "board: %s (%s%s%s): %s\n", board->name, board->description,
		    soc_of_its_own ? ", " : "", soc_of_its_own ? board->soc : "", features[0] ? features : "no features listed");
	} else {
		snprintf(line, sizeof(line), "board: not one of the %u this kernel knows (/chosen/darwin-board): no device "
		    "of a phone is touched\n", hakios_board_count);
	}
	board_log_line(line);
	board_dt_inject_d93ap_nodes(board);
}

SYSCTL_NODE(_hw, OID_AUTO, board, CTLFLAG_RD | CTLFLAG_LOCKED, 0, "the board this kernel runs on");

static int
sysctl_board SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1)
	const struct hakios_board *board = hakios_board();
	char features[HAKIOS_FEATURES_TEXT];
	const char *text;

	switch (arg2) {
	case 0: text = board ? board->name : "unknown"; break;
	case 1: text = board ? board->soc : "unknown"; break;
	case 2: text = board ? board->description : "unknown"; break;
	default:
		features_text(board, features, sizeof(features));
		text = features;
		break;
	}
	return SYSCTL_OUT(req, text, strlen(text) + 1);
}

SYSCTL_PROC(_hw_board, OID_AUTO, name, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, sysctl_board, "A", "");
SYSCTL_PROC(_hw_board, OID_AUTO, soc, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 1, sysctl_board, "A", "");
SYSCTL_PROC(_hw_board, OID_AUTO, description, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 2, sysctl_board, "A", "");
SYSCTL_PROC(_hw_board, OID_AUTO, features, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 3, sysctl_board, "A", "");
