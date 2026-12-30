<!-- SPDX-License-Identifier: MIT -->

# Source map

The paths in this table are relative to the original Venice project root. They identify source material in the v520 development tree. The host tests do not depend on those paths. The row numbers are one-based positions in the kernel link list. For each of these six rows the object in that list matched the digest in the build manifest.

<!-- paths of the old layout -->

| Row | Original input | Portable files and changes |
| --- | --- | --- |
| 864 | `drivers/xnu-venice-p1-cpufreq-v13/src/board/dvfs.h` and `control.h` in the same directory | `control/levels.h` retains the three-domain load selector and its index constants. `control/policy.h` adapts the active-sample decision logic to an explicit state structure. It uses the supplied pulse, summarizes domain loads and limits burst duration. |
| 864 | `docs/wlan-1396/perf1399/frame_gate.inc`, `control-v13.patch` and `test_gate.c` | `control/frame_gate.h` moves the worker state to the caller and makes the helpers inline. `tests/test_frame.c` carries the cadence regression cases. `control/policy.h` uses the frame-specific temperature threshold from the patch. |
| 866 | `platform/venice-defaults-v2/ddr_v3/src/board/ddr.c`, `venice_ddr_cooperate.h` and `docs/wlan-1396/perf1401/ddr-v3.patch` | `control/memory.h` selects the Venice phase table and integer vote routines with a two-field input descriptor. The serialized vote planner in `control/policy.h` models acknowledged cache entries and delayed downscaling without the kernel transaction path. |
| 878 | `platform/venice-defaults-v2/thermal_v4/src/board/venice_thermal_core.h` | `control/thermal.h` retains domain assignment, bank dimensions and the sample reduction. The hardware address fields and sensor labels were removed. |
| 1176 | `diagnostics/auditfix-usb-ios-parity-v6/src/usb_venice/src/venice_usb_ncm_core.h` and `docs/r1430-continuation/usb-next/ncm.patch` | `usb/ntb16.h` contains little-endian helpers, block parameters, notifications, framing and a datagram iterator. `usb/tx_queue.h` is a new serialized host model of the close and generation checks in the patch. It owns a small ring and uses a 64-bit generation. |
| 1185 | `drivers/xnu-venice-p4-vidc-iris-v4/src/iris_hfi_gen2_queue.h`, `iris_hfi_gen2_proto.h` and `iris_hw_pebble.h` | `video/iris_packet.h` combines only the packet types, constants, size limits, builder, validation and cursor. The original BSD-2-Clause-Patent notice is retained. |
| 1191 | `platform/venice-defaults-v2/periph_ext_v5/src/ir_spi_proto.h` and `ir_spi_proto.c` | `infrared/ir_spi_proto.h` and `infrared/ir_spi_proto.c` contain timing, pulse encoding and cooldown accounting. Board mapping and physical transport are omitted. |

<!-- end -->

The remaining tests and `check.sh` were written for this portable package. All host adapters and test vectors are independent of the kernel build. The link list identifies the device implementations that motivated this package. The portable adapters were tested on the host only.
