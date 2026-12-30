<!-- SPDX-License-Identifier: MIT -->
# Xiaomi 18 · Venice

[Portable sources](port/README.md) · [Device results](STATUS.md) · [中文版](START_CN.md)

Maintained by [@lcwanderer](https://github.com/lcwanderer). This port targets the Xiaomi 18 standard model (SM8950, Adreno 845). The R1454 engineering build reached SpringBoard, acquired a Wi-Fi lease and mounted an APFS data volume. Run `make check-venice` from the repository root for the [host tests](BUILDING.md).

## System files

Apple system files must be obtained separately. For the integration build, use the [iPhone 16 Pro restore IPSW](https://ipsw.me/download/iPhone17,1/24C69) for iOS 27.3 (24C69, iPhone17,1, D93AP). Use `python3 -B device/xiaomi/venice/check_ios.py ipsw "$IPSW"` to verify the file before extraction. See the [deployment guide](DEPLOY.md) and [agent instructions](../../../AGENTS.md). A stock device also needs the Venice loader, matching kernel, board firmware and provisioned volumes. The first-install tooling is not included.

## Common profile

This package describes the standard Xiaomi 18 for HakiOS common. Its public profile selects one CPU and enables no optional board features. It supplies enough information to validate the board, generate the common headers and discover the product.

The development reference is **R1454 / v520**, which used Wi-Fi driver revision v255. That reference describes a separate integration build. The common profile here carries no vendor firmware, system image, device-specific credentials or guest identifiers. Passing the host checks does not establish hardware support, network connectivity or a bootable image.

## How to read the configuration

The board and SoC files use the HakiOS parser. They are handwritten descriptions. The board has no storage grant, loader match, firmware placement or framebuffer address. The SoC window describes the interrupt controller's address range for the schema. It grants no device access. The eight physical cores describe the chip. The one-core setting is a conservative profile choice.

The product and defconfig live in the common checkout. See [BUILDING.md](BUILDING.md) for host checks. For a standalone copy of the board description, use the corresponding kernel checkout and its `Documentation/porting.md`.

## Field provenance

The original Venice design notes and the integration build records below are source references. They need not be present in a public checkout.

| Fields | Source and scope |
| --- | --- |
| `venice`, Xiaomi 18, `xiaomi`, `hakios_venice`, `sm8950`, `pebble` | The Venice board and product definitions, cross-checked against the R1454 hardware summary. The product name follows common's `hakios_<codename>` convention. |
| CPU count, RAM and storage | The reference product hardware inventory lists 8 cores and the 12 GB / 512 GB retail configuration. Capacity labels identify the reference variant only. |
| Adreno 845, 1120 × 2436 | The R1454 graphics summary and the Venice panel geometry notes, also recorded by the original product definition. Pixel dimensions do not supply a framebuffer address. |
| SoC name, PSCI, core shift, GIC distributor, redistributor and extent | The original handwritten Venice SoC description, `platform` section. The affinity shift is 8. The interface uses SMC. |
| I/O window | The same platform description. The exclusive end equals the redistributor base plus its extent. The product profile does not claim ownership of the remaining range. |
| `sm8xxx`, arm64 and 64-bit target | Common's `OcSocLib.family` groups SM8-prefixed names here. The original Venice board makefile supplies the architecture. No generic graphics engine or firmware layout is selected. |
| Product guard, image header 4, 4096-byte header page, Android 17 and product layout flags | The original Venice `board.mk` and `product.json`. Header page size is distinct from the kernel's virtual memory page size. The first API level was unspecified and remains null. |
| Empty feature list, software backlight choice, CPU limit and defconfig name | The original Venice board and first diagnostic profile, with the explicit one-core argument from common's `phone_first_defconfig`. No CPU index or affinity is forced. |
| Verbose mode, screen console and peripheral arguments | The Venice first diagnostic profile's explicit peripheral-off settings. The public profile also denies storage writes explicitly, inherits no other defconfig and leaves the thermal policy at the common default. |
| Empty guest metadata | Public packaging choice. An explicit empty object prevents the profile reader from substituting the example guest when loading this manifest. |
| R1454, v520 and v255 | The development run manifest and v520 build report agree on the project and wireless revisions. These labels do not select a driver in common. |

All newly authored device data and documentation in this package are licensed under MIT.
