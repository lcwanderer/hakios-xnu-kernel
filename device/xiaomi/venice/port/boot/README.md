<!-- SPDX-License-Identifier: MIT -->
# Venice system selection menu

This standalone C11 component interprets the three side buttons and draws a
portrait system selection menu into caller-owned RAM. A terminal result reports
a choice to the caller. The component has no device interface, persistent
storage, loader, or control over the selected system.

## Run the host tests

Use Python 3, a C11 compiler with the GCC or Clang atomic builtins, and POSIX
threads. The runner builds in a temporary directory below this folder and
removes the temporary files on exit. Set `CC` to select the compiler.

```sh
python3 -B check.py
python3 -B check.py --sanitize
```

Both commands run the optimized tests. The second also runs AddressSanitizer
and UndefinedBehaviorSanitizer. No phone, SDK, image files, graphics libraries
or downloaded assets are needed.

The tests exercise 21 core cases, a 30,000-event concurrent queue test,
missing and out-of-order key samples, and every combination of the four
timed pages and eight countdown values. They also cover the final selection
page. Each incremental rendering is compared with a fresh full-frame draw,
with guard words around all four buffers.

## Interaction

| Current page | Input | Result |
| --- | --- | --- |
| HyperOS | Power press and release | Default choice |
| HyperOS | Volume Down press and release | Highlight iOS |
| iOS highlighted | Power press and release | Show review |
| Review | Press Power again | Ask for release |
| Release prompt | Release Power after a valid press | Draw final selection and wait for its acknowledgement |
| Review | Volume Down press and release | Cancel |
| Any timed page | Volume Up press and release | Return to the default choice |

A held button at entry must be released before a new press counts. A valid
press requires at least 40 ms of neutral input followed by at least 40 ms
pressed. The ordinary countdown lasts eight seconds and restarts on accepted
input. There is a 24-second absolute session limit and a 500 ms deadline for
a frame acknowledgement. Input loss, ambiguous simultaneous keys, missed
deadlines and mismatched acknowledgements return the default choice.

## Embedding the component

1. Start a session with `vmc_open`, a new nonzero epoch and monotonic time in
   nanoseconds. Zero a separate `vmc_input` and `vmc_raster` for this session.
2. Give one producer the validated input samples. `vmc_keys` requires an initial
   snapshot with both input groups, then consecutive ordinals starting from
   that snapshot at 1. Set the pending and valid masks to the changed groups.
   Pass an explicit input failure to `vmc_lost`. A producer using this adapter
   should not also feed `vmc_observe` directly.
3. On one consumer, call `vmc_step` to consume events and request the next
   frame. A `VMC_DRAW` result supplies an epoch and serial. Call `vmc_render`
   with the same pair of buffers for the lifetime of the raster cache.
4. Call `vmc_ack` with that epoch and serial when the display owner reports
   completion. Retiring a buffer alone is insufficient. Input can continue
   while the display owns a frame. Do not reuse either buffer before it
   becomes available. At termination, stop both participants before resetting
   the session or its buffers.

The first snapshot uses a power-key group and a GPIO group. The power-key
group encodes Power at bit 7 and Volume Down at bit 6, both active high.
GPIO bit 0 is active low for Volume Up. These are plain sample bytes supplied
by the caller. This component never reads a hardware register.

The two buffers must be distinct, 32-bit aligned, ordinary memory. Each holds
1120 × 2436 pixels at 4480 bytes per row, or 10,913,280 bytes. Pixels are
opaque `0xFFRRGGBB` words. Keep the cache, frame, counters and control objects
outside both buffers. The initial redraw covers the entire surface. The two
selection marks, prompt and countdown use bounded updates on later frames.
The maximum combined incremental copy is 1,331,072 bytes.

## Source history and scope

The following source paths are relative to the original HakiOS project.
They identify the origin of the release files and are not build dependencies.

| Release files | Source and changes | SPDX license |
| --- | --- | --- |
| `menu.c`, `menu.h` | Unchanged state machine and bounded event queue from `platform/venice-menu-core-v1/` | BSD-2-Clause-Patent |
| `menu_keys.c`, `menu_keys.h` | `vm2_keys` and sample layout from `platform/venice-menu-core-v2/menu2.c` and `menu2.h`. The adapter retains only per-session input validation and has no bus or display binding. | BSD-2-Clause-Patent |
| `render.c`, `paint.inc` | RAM renderer and dirty regions from `platform/venice-menu-core-v2/`. This edition has local includes, simplified labels, a new drawing backend and prompt invalidation when leaving the final preview. | BSD-2-Clause-Patent |
| `test_menu.c` | Core, queue and raster tests from `platform/venice-menu-core-v1/test.c`. Uses synthetic timings and omits the external hardware fixture. | BSD-2-Clause-Patent |
| `geometry.h` | Original integer drawing primitives, vector lettering and geometric artwork for this release | MIT |
| `test_ui.c`, `check.py`, this guide | Independent adapter and screen tests, host runner and documentation | MIT |

The R1310 / v416 link included the interaction core and input adapter through
`platform/venice-menu-entry-v3/` and `platform/venice-menu-entry-v4/`.
The R1454 / v520 link instead used `platform/venice-defaults-v2/bsd_init_v6/`
and `platform/venice-defaults-v2/buttons_v7/`. The latter uses the same
three input bit conventions. The v520 link did not contain the `vmc_*` or
`vm2_*` interaction symbols. This is an independent menu component with host
test coverage. Integration and a working dual-system startup sequence require
separate verification.

Existing source license identifiers are retained. See the repository-level
license texts for BSD-2-Clause-Patent and MIT.
