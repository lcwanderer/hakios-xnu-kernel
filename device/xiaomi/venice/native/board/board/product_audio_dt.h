/* SPDX-License-Identifier: APSL-2.0 */
#ifndef HAKIOS_PRODUCT_AUDIO_DT_H
#define HAKIOS_PRODUCT_AUDIO_DT_H

#include <stdint.h>

/*
 * Exact real /device-tree/product, /device-tree/product/audio, and /device-tree/chosen
 * properties extracted offline from out/identity-24c69-d93ap/DeviceTree.d93ap.bin
 * (iOS 27.3 / 24C69 D93AP / iPhone17,1).
 *
 * Eliminates repeated std::logic_error exceptions observed in audiomxd:
 *   EDTUtilsImpl.h:46  mEntry == MACH_PORT_NULL  IODeviceTree:/product/audio
 *
 * All fills on existing /product and /chosen nodes are strictly non-destructive:
 * existing properties (including /chosen/darwin-board, boot-args, memory-map,
 * and identity-24C69-d93ap.bin keys) are never overwritten.
 * Do NOT copy syscfg keys (MiGH/MiGB/SpPH/SpGH) that do not exist on Venice.
 */

struct hakios_dt_u32_prop {
	const char *name;
	uint32_t    value;
};

struct hakios_dt_str_prop {
	const char *name;
	const char *value; /* NUL-terminated; length written is strlen(value) + 1 */
};

/* 17 verified non-syscfg u32 properties from DeviceTree.d93ap.bin:/product/audio */
static const struct hakios_dt_u32_prop k_hakios_product_audio_u32_props[] = {
	{ "acoustic-id",                     8016u }, /* 0x1f50 from stock D93AP DT */
	{ "enabledChannels",                 15u   }, /* 0xf */
	{ "historyChannels",                 15u   }, /* 0xf */
	{ "supportedChannels",               15u   }, /* 0xf */
	{ "stereo-sound-recording",          1u    },
	{ "use-case-struct-version",         1u    },
	{ "voiceTriggerChannels",            1u    },
	{ "wireless-splitter",               1u    },
	{ "supports-auto-mic-mode",          1u    },
	{ "supports-spatial-audio-capture",  1u    },
	{ "supports-barge-in",               1u    },
	{ "supports-mic-modes-telephony",    1u    },
	{ "supports-audio-mix",              1u    },
	{ "supports-always-listening",       1u    },
	{ "supports-concurrent-hp-lp-mics",  1u    },
	{ "supports-advanced-vp-chatflavor", 1u    },
	{ "supports-spatial-facetime",       1u    },
};

/* Verified non-syscfg D93AP /product metadata (filled only when missing) */
static const struct hakios_dt_u32_prop k_hakios_product_u32_props[] = {
	{ "island-notch-location",           144u  },
	{ "artwork-device-subtype",          2622u },
	{ "artwork-scale-factor",            3u    },
	{ "has-boot-chime",                  1u    },
};

static const struct hakios_dt_str_prop k_hakios_product_str_props[] = {
	{ "product-name",                    "iPhone 16 Pro" },
	{ "product-description",             "iPhone 16 Pro" },
	{ "sub-product-type",                "iPhone17,1"    },
	{ "fdr-product-type",                "iPhone17,1"    },
	{ "artwork-device-idiom",            "phone"         },
	{ "artwork-display-gamut",           "P3"            },
};

/* Verified non-sensitive D93AP /chosen metadata (filled only when missing) */
static const struct hakios_dt_u32_prop k_hakios_chosen_u32_props[] = {
	{ "protected-data-access",           1u },
	{ "sepfw-load-at-boot",              1u },
	{ "txm-secure-channel",              1u },
};

static const struct hakios_dt_str_prop k_hakios_chosen_str_props[] = {
	{ "crypto-hash-method",              "sha2-384" },
	{ "secureboot-key-scheme",           "rsa4096"  },
	{ "boot-type",                       "local"    },
	{ "cs-system-policy",                "default"  },
};

#define HAKIOS_PRODUCT_AUDIO_DT_PATH     "IODeviceTree:/product/audio"
#define HAKIOS_PRODUCT_DT_PATH           "IODeviceTree:/product"
#define HAKIOS_CHOSEN_DT_PATH            "IODeviceTree:/chosen"
#define HAKIOS_PRODUCT_AUDIO_ACOUSTIC_ID 8016u

#endif /* HAKIOS_PRODUCT_AUDIO_DT_H */
