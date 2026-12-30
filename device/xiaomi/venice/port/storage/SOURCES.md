<!-- SPDX-License-Identifier: MIT -->
# Source and license map

The reference is the HakiOS v520 storage integration. Paths in the table
identify files in that source tree. They are provenance labels, not runtime
dependencies. The public subset is independently buildable in this directory.

<!-- paths of the old layout -->

| Release files | Source in the development tree | Changes | SPDX |
| --- | --- | --- | --- |
| `include/storage_bounds.h`, `src/storage_bounds.c` | `storage/venice-data-live-v30/src/ufs5_log_bounds.h`, `data_policy.inc`, `data_live.inc` | Extracted range predicates, parameterized geometry, and retained subtraction-based overflow guards. Removed controller state and physical addressing. | BSD-2-Clause-Patent |
| `include/checkpoint.h`, `src/checkpoint.c` | `storage/venice-data-live-v30/src/data_live.inc`, functions `vdl_nx_geometry` and `vdl_verify_checkpoint` | Replaced platform structs and controller reads with byte decoders and a callback. Added strict profile, ring cursor, duplicate and overlap checks for the supported subset. | BSD-2-Clause-Patent |
| `include/dirty_runs.h`, `src/dirty_runs.c` | `storage/venice-data-live-v30/src/data_io.inc` and `ufs5_data.h` | Kept the bucket and run sizes and monotonic completion policy. Replaced controller operations with a callback, used C11 atomics, and added an exhaustion guard. | BSD-2-Clause-Patent |
| `tests/test_commit_model.c` | `storage/venice-data-live-v23/tests/test_v23_low_latency.c` | Retained the in-memory scheduling and contention tests. Replaced process classification with an explicit workload class and synthetic records. Removed private geometry, source-tree inspection and telemetry. | BSD-2-Clause-Patent |
| `tests/test_storage.c`, `tests/test_checkpoint.c`, `tests/run.py`, `Makefile`, `README.md`, `SOURCES.md` | New release fixtures, harness and documentation | Synthetic inputs and relative build paths only. | MIT |

<!-- end -->

## Integration correspondence

The development manifest and final v520 link list agree on the APFS writer
and read-write vnode rows 904 and 907, the controller row 1164 and the
platform adapter row 1166. The writer and vnode rows use the v23 tree. The
controller includes the v30 Data policy and run planner. The adapter includes
the v30 checkpoint logic, with the same checkpoint source in the later
integration staging copy. The table describes extracted host policies and
their tests, not object replacements. No XNU translation unit, controller
driver, platform image, firmware, release identity file or live receipt is
part of this subset.

## Licensing

The existing BSD-2-Clause-Patent source notices remain in their derivatives.

New release-only materials use MIT. See the repository license directory
for [BSD-2-Clause-Patent](../../../../../LICENSES/other/BSD-2-Clause-Patent) and
[MIT](../../LICENSE).
