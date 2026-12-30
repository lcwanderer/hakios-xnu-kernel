# HakiOS on Xiaomi 18 · Verification status

<!-- SPDX-License-Identifier: MIT -->

**Engineering checkpoint R1454** · Xiaomi 18 standard model (`venice`) · arm64e · iOS 27.3

The integrated system booted from RAM, rendered the desktop on the phone, joined Wi-Fi and applied a DHCP lease. A separate image written to slot A matched a full partition readback. **A cold boot from that image without a computer remains unverified.**

This page describes the integrated engineering system. See the [source index](port/README.md) for the portable components included here. A clean build and an equivalent device run from the public sources alone have yet to be demonstrated.

## Which build was tested?

R1454 identifies a device run. The two build profiles use the same 1,200 link inputs and produced byte-identical kernels and payloads. The payload is 25,868,864 bytes. Both link reports show zero unresolved symbols and 5,139 initializers, unchanged from the baseline.

| Profile | Payload capacity | Free bytes | Evidence |
| --- | ---: | ---: | --- |
| `v520` | 48 MiB | 24,462,784 | RAM boot in R1454. The device returned to HyperOS on slot B. |
| `v520_32a` | 32 MiB | 7,685,568 | Separate 96 MiB slot A image. Full readback matched and slot B remained active. |

The capacities refer to the payload area within each image. The slot A check establishes what was stored. Cold startup, menu selection, booting both systems and returning to the menu still need a complete untethered test.

## Device evidence and limits

Unless noted otherwise, measurements are from R1454. Counts cover this run only.

| Area | Observed | Still open |
| --- | --- | --- |
| Wi-Fi | The device found 8 access points, joined a network and applied an acknowledged DHCP lease. The test notes also report successful external connectivity, DNS and HTTPS checks. | The captured counters independently confirm the lease. The external checks rely on the test notes. Settings could report a failed join despite connectivity. The transmit queue reported 1,293 full events. These are not a packet-loss count. Reconnection and sustained load need testing. |
| GPU and display | The Adreno 845 hardware path was active. Display counters recorded 2,878 frames and 2,753 synchronization events at a 120 Hz target, with zero synchronization timeouts. | The busiest of 13 framebuffer reporting windows recorded 359 frames in 5.004 seconds, about 71.7 fps. The mixed workload establishes neither a frame-rate ceiling nor sustained 120 fps. An overlay blur artifact reported in R1452 still needs visual confirmation. |
| APFS data | The final transaction in R1453 matched the initial transaction in R1454 at 67,889. The data volume mounted at `/private/var` and synchronized at 67,947. No checksum errors were reported. | Transaction continuity across a clean restart does not validate every file or setting. Recovery after an unexpected restart remains unverified. |
| USB | CDC control and NCM traffic worked during the run. The controller reported a clean stop on exit. | Reconnection after unplugging and operation after a cold start need separate tests. |
| Audio and haptics | The audio path accepted and fed 1,007,256 PCM frames with zero reported drops. Both amplifiers acknowledged shutdown. | Earlier reports of audible noise remain unresolved. Microphone quality, vibration feel and vibration during ringtone previews need direct checks. |
| Return to HyperOS | Slot B remained active, the boot count increased by one and the monitored system services returned. No GPU timeout was recorded on return. | One Android process received signal 6 during the return. Its cause and impact remain unknown. |
| Other hardware | R1454 provides no end-to-end acceptance result for these functions. | Bluetooth pairing and audio alongside Wi-Fi, cellular calls and data, camera preview and recording, repeated sleep and wake, and battery life remain unverified at this checkpoint. |

For comparisons, keep the boot profile, workload and observation window consistent. Record screen output separately from display timing, connectivity separately from the Settings message, and cold-start behavior separately from image readback.
