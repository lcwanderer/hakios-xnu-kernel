<!-- SPDX-License-Identifier: MIT -->

# Venice peripheral logic

This directory contains portable C11 code and synthetic tests extracted from the Venice device port. It builds independently of the kernel and uses only host memory. Nothing here starts a driver, contacts a device, issues a clock vote or transmits a packet.

## Run the tests

Use a C11 compiler with AddressSanitizer and UndefinedBehaviorSanitizer available. From this directory, run

```sh
CC=clang ./check.sh
```

The script compiles six tests at `-O2`, then rebuilds all six with both sanitizers. It treats warnings as errors and removes the temporary binaries on exit. It needs a writable working directory. The packet tests use the little-endian layout of the target platform.

## Components

| Code | Role | What the host checks |
| --- | --- | --- |
| [CPU levels](control/levels.h) and [policy](control/policy.h) | Map three domains of load samples and debounced input to requested performance indices. Lower indices represent higher levels. | [Load thresholds, burst duration, cooldown, thermal limits and invalid samples](tests/test_control.c) |
| [Frame gate](control/frame_gate.h) and [memory](control/memory.h) | Promote a sustained stream of render hints to the memory load profile, translate phases into DDR and last-level cache targets, and compute bounded bandwidth votes. | [Frame cadence, dwell, timestamp rollback, warm samples and idle release](tests/test_frame.c) |
| [Thermal summary](control/thermal.h) | Aggregate 60 available positions across seven sensor banks into CPU, GPU, signal processor and SoC peaks. | [Missing samples, unused positions, domain maxima and control input](tests/test_thermal.c) |
| [USB framing](usb/ntb16.h) and [queue](usb/tx_queue.h) | Pack and unpack CDC-NCM NTB16 blocks and discard queued work across a simulated link close. | [Single and multiple datagrams, alignment, ring wrap and reconnect](tests/test_usb.c) |
| [Infrared encoder](infrared/ir_spi_proto.c) | Compute integer carrier timing and encode raw, NEC, NEC repeat and RC-5 pulses into a caller-supplied buffer. | [Pulse duration, duty cycle, capacity and cooldown](tests/test_ir.c) |
| [Iris packets](video/iris_packet.h) | Build Gen2 packet groups and walk validated subpackets in a byte buffer. | [Round trips, payload order, truncation and capacity](tests/test_video.c) |

## Integration boundaries

Initialize each state object to zero and serialize calls for that object. The host policy accepts increasing microsecond timestamps, whole-percent utilization and temperatures in tenths of a degree Celsius. The caller supplies a debounced pulse and finger state. Use a negative temperature for a missing or stale thermal sample. The thermal summary reports how many readings are present, so a consumer can reject an incomplete set before using its maximum.

The optional frame policy requires three separate nonempty polls with gaps of at most 50 ms. The promotion lasts up to 256 ms from the last qualifying poll. It updates the memory request only. The host model includes a 250 ms dwell after a memory increase and exposes an explicit completion step. A held or failed request cannot establish a new cached phase. Use `venice_vote_plan` before computing the profile. The exit phase terminates the session. Start with a fresh state for the next one.

The control harness accepts normalized observations. Platform-specific sampling, effective frequency limits, scheduling, clock operations and thermal actuation remain outside this package. The model cannot measure actual clock rates, power draw or rendering performance.

The USB queue is single-owner. Keep the generation returned by `venice_tx_open` and supply it to enqueue and batch operations. Use the queue wrapper for the fixed eight-slot ring. Direct callers of the multi-frame packer must supply consistent circular indices, a power-of-two slot count and its corresponding mask. Synthetic payloads are opaque bytes. The package has no interface attachment or network configuration.

Infrared output is a byte array. The video routines work on packet structures alone. Neither physical output nor media processing is exercised by these tests.

## Source notes and licensing

[Source map](SOURCES.md) records the original relative source locations and the differences between the extracted routines and the host adapters. Source headers carry their individual SPDX notices. The Iris packet subset retains BSD-2-Clause-Patent. The independent Venice additions, test harness and documentation carry MIT. See the containing repository's licence notices for the corresponding texts.
