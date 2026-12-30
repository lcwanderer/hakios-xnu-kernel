<!-- SPDX-License-Identifier: MIT -->
# Venice source index

Run `make check-venice` at the repository root. The test runners compile C11 and C++17 code in temporary directories. They use in-memory fixtures and need no phone, firmware, network access or Apple SDK.

| Directory | Included code | Scope of the tests |
| --- | --- | --- |
| [wlan](wlan/README.md) | STA descriptor selection, completion accounting, credits and DHCP lease observation | Synthetic traffic, address confirmation and expiry. No radio or credentials. |
| [graphics](graphics/README.md) | Queue pressure, buffer ownership, writer selection, frame history and memory votes | Scheduling decisions. GPU commands, visual quality and timing require device tests. |
| [peripherals](peripherals/README.md) | CPU and memory levels, thermal aggregation, USB NCM framing, infrared encoding and video packet construction | Portable calculations and protocol models. Graphics uses the same frame classifier. |
| [storage](storage/README.md) | Volume bounds, checkpoint validation, dirty runs and commit scheduling | Memory-only block reader, concurrency and error cases. No disk I/O. |
| [boot](boot/README.md) | Historical v416 menu, button state machine and RAM renderer | Menu behavior and pixel comparisons. This menu was absent from the v520 link. |

## Relationship to R1454

This inventory describes the five portable suites. See [native sources](../native/sources.json) and [host image preparation](../bootstrap/README.md) for the additional, unbuilt native driver and boot sources.

The [device report](../STATUS.md) refers to an integrated development tree. The v520 and v520_32a manifests each list 75 custom inputs. The final links replace 48 of 1,176 baseline positions and append 24. Three other specified inputs were already present. Counts below describe that inventory, not the number of published drivers. A host adaptation can cover only a small part of an object.

| Engineering area | Inputs | Coverage in the portable suites |
| --- | ---: | --- |
| Startup and core | 12 | Product metadata and discovery profile. See the separate historical menu above. |
| Wi-Fi | 3 | Selected queue and lease logic |
| Short-range radio | 2 | No integrated device transport |
| Graphics and display | 6 | Queue and access policies |
| Audio and haptics | 3 | No device calibration or audio stack |
| Power and thermal | 6 | Load selection and thermal policy |
| Input and sensors | 2 | Historical button events only |
| Storage | 4 | Range and checkpoint checks, commit models |
| Wired connectivity | 2 | USB NCM framing and queue model |
| Mobile data and peripheral buses | 13 | Selected portable peripheral routines |
| Imaging and multimedia | 3 | Video packet handling only |
| System-specific components | 19 | Excluded |

The profile has no loader target, device-specific guest data or write access. Firmware, prebuilt objects, SDKs, system images, credentials, provisioning material, raw measurements and applications are outside this distribution. Never use this profile as a flashable build. Contributions should include provenance, applicable license notices and synthetic regression cases. Keep private test artifacts outside the repository.
