<!-- SPDX-License-Identifier: MIT -->
# HakiOS Venice Wi-Fi host tests

This directory brings the portable parts of the Fig v2 station path into a
standalone C11 test suite. The source baseline is the v255 wireless component
selected by HakiOS Venice build v520, plus the interface selection helper from
its DHCP companion.

## Build and run

A C11 compiler, Make and a POSIX shell with `mktemp` are sufficient. Run
these commands from this directory.

```sh
make check
make check CC=gcc
make sanitize CC=clang
```

The last command requires the AddressSanitizer and UndefinedBehaviorSanitizer
runtimes. Each target builds the tests in a temporary directory and removes
the executables on exit. The tests use generated in-memory examples. They
open no network sockets, read no system configuration and require no phone,
driver, elevated privileges or external downloads.

## What is covered

| Header | Behavior under test |
| --- | --- |
| [sta.h](include/hakios/wlan/sta.h) | Classify ordinary untagged IPv4, IPv6 and ARP traffic. Preserve unrelated descriptor fields and explicit per-packet indexes. Select a receive metadata version from capabilities supplied by the caller. |
| [management.h](include/hakios/wlan/management.h) | Match single and batched management completions to outstanding submissions. Keep success, discard, inspection, missing acknowledgement and unmatched reports separate. |
| [credits.h](include/hakios/wlan/credits.h) and [release.h](include/hakios/wlan/release.h) | Check the 512-entry release queue in four-word units. Keep one slot unused, reserve space for a complete chain and reject stale or unpublished returns. Compare status values supplied by the caller. |
| [lease.h](include/hakios/wlan/lease.h) | Decode DHCPv4 request, ACK and NAK metadata for an already accepted local client. Track a bounded request window, association changes, lease expiry and confirmation that the interface has the expected address. |
| [policy.h](include/hakios/wlan/policy.h) | Confirm opt-in and select a wireless interface distinct from the USB interface. |
| [wire.h](include/hakios/wlan/wire.h) | Read and write unaligned integer fields without host byte-order assumptions. |

### Using the lease observer

The integration supplies a monotonic timestamp in microseconds, the station's
current radio, peer and join generations, and the local interface assignment.
Use a separate zero-initialized `struct wl_lease` per station.

1. Pass only traffic already admitted by the existing network stack to
   `wl_decode`. Set the direction to transmit only after successful submission.
   Supply the same `struct wl_policy` throughout the exchange. Its optional
   reserved network and mask are host-order numbers. A zero mask disables that
   additional exclusion.
2. Call `wl_observe` only when decoding succeeded. The 30-second request
   window limits which replies can match. A matching NAK clears the pending
   request. An ACK is tracked for at most five minutes, even on a longer lease.
3. Call `wl_applied` with the address independently reported by the same
   interface. Reset the state on disconnect and increment the relevant
   generation on a change of radio, peer or connection. Keep the state local
   and serialize reads and updates.

The observer never assigns an address. An accepted reply alone does not prove
that the interface has the address, a working route or Internet connectivity.

## Scope and verification

The station classifier describes traffic the caller already accepted.
Classification does not validate a packet for delivery. The management
counters are observations only. The caller owns the outstanding set and
resets it at the start of each attempt. The queue and status functions model
numbers passed by the caller and perform no hardware access.

The tests cover every pair of aligned release cursors for requests of one
to four entries, as well as wraparound, truncation, inconsistent replies,
duplicate completions and connection changes. The protocol examples use
synthetic values, including the IPv4 documentation range defined in RFC 5737.
Successful host tests establish only the behavior of these functions. This
package does not bring up a radio or perform a live network test.

See [source and license notes](NOTICE.md) for the extraction boundaries.
