<!-- SPDX-License-Identifier: MIT -->
# Display queue and memory policy tests

These host tests exercise the decisions made when a display queue fills, a surface is
still being read, or memory load changes. They use synthetic events and run without
a device, a kernel tree or graphics libraries. They do not build a kernel driver.

## Running the tests

Keep the adjacent peripherals directory for the shared frame classifier. Use Python 3, a C11 compiler and a C++17 compiler. The optional sanitizer run needs
the address and undefined behavior sanitizers provided by the compiler.

```sh
make check
make sanitize
```

Without make, run `python3 -B check.py` and `python3 -B check.py --sanitize`.
Set `CC` and `CXX` to select compilers. Each run creates a temporary directory here
and removes its executables when finished. A failed assertion exits with an error.

## What the tests cover

| Test | Policy |
| --- | --- |
| [Queue pressure](pressure_test.cpp) | The [basic thresholds](depth.h) and [admission policy](pressure.h) preserve FIFO order while the allowed number of outstanding requests changes. |
| [Surface ownership](surface_guard_test.cpp) | [Preflight](surface_guard.h) rejects incompatible slots. A changed write mark can request earlier backpressure when two later requests are already queued. |
| [Frame history](mfb_cost_test.cpp) | A [bounded ring](mfb_cost.h) waits for a specified time or a long frame after a run of short frames, then drains in order. |
| [Buffer access](writer_plan_test.cpp) | A [writer index](writer_plan.h) and a full walk find the same first blocked writer even when ownership changes between walks. |
| [Frame hints](frame_gate_test.c) | [Frame and touch hints](../peripherals/control/frame_gate.h) can request the memory load phase after three distinct polls. The test covers gaps, clock rollback, thermal cancellation and release. |
| [Vote accounting](ddr_history_test.c) | [Counters](ddr_history.h) distinguish a successful update from an unchanged, deferred or failed request. |

## Model boundaries

All timing arguments are in microseconds. Initialize each state to zero and use a
single caller or an appropriate lock for each state. The queue policy requires a
120 Hz asynchronous presenter with three slots. First check `pressureEligible`.
Mode 1 limits admission to two requests under sustained pressure. Mode 2 can limit
it to one. Neither mode changes the backing buffer count. A producer waiting for
admission is tracked separately.

A zero return from `holdPreflight` means a full ownership check is still required.
It never authorizes a write. A nonzero completion mark is useful for timing only
when the same mark survives the wait and publication checks. The model cannot
measure GPU execution, display timing or visible image quality.

Use a writer index only for repeated checks on one immutable descriptor list.
Supply a nonzero flag value that identifies a pure read and the caller's buffer
limit. Unknown or combined flags stay in the index. If the plan is invalid, use a
full walk. Each walk still needs current handles and ownership. Validation,
synchronization and submission must always use the full descriptor list.

The memory policy starts disabled. Its input phases are idle (0), load (1) and
interactive (2). A caller supplies the thermal permission on every tick. A
positive result from `dv_fg_request` requests evaluation of the returned memory
phase. The accounting model also accepts two low-power phases (4 and 5) and
excludes the stop event (3). It contains no hardware vote values.
