<!-- SPDX-License-Identifier: MIT -->
# Storage checks for the Venice port

This directory isolates storage policies from the v520 integration so they
can be reviewed on a host. The library operates on memory, block indices and
callbacks. The tests build synthetic metadata and anonymous workload records.
They do not require an image, a device, a kernel build, network access or
elevated privileges.

## Run the tests

Use Python 3.9 or later with a C11 compiler, a POSIX threads implementation
and Make. The scheduling fixture also uses the atomic builtins provided by
Clang and GCC. From this directory, run

```sh
make test
make sanitize
```

The second target requires AddressSanitizer and UndefinedBehaviorSanitizer.
The runner compiles in a temporary directory and removes it on exit. Without
Make, use `python3 -B tests/run.py` or add `--sanitize`. The compiler defaults
to `cc`. Set `CC` to a compiler executable to select another toolchain.

## Interfaces

| Header | Purpose |
| --- | --- |
| [storage_bounds.h](include/storage_bounds.h) | Check nonempty spans, translate aligned Data requests and reject overlaps, arithmetic overflow and access beyond the reserved tail. |
| [checkpoint.h](include/checkpoint.h) | Validate container checkpoint metadata and return the transaction, object map and descriptor position only after all required checks succeed. |
| [dirty_runs.h](include/dirty_runs.h) | Coalesce consecutive dirty buckets, clamp the last run to the array and acknowledge only generations present before the callback. |

### Volume boundaries

The outer capacity and owner start use block units. Every child coordinate
is relative to the owner. Each range has a start and count, with an exclusive
end. The layout requires a protected prefix, a log region, a resources region,
a Data region and a reserved suffix, in that order. Interior gaps are allowed.
The Data region must end at the start of the suffix. Both guard lengths must
be positive. A successful translation reports an index in the outer array.
No operation acquires access to a storage controller.

### Checkpoint inspection

Pass an independently established profile and a callback that copies one
4 KiB block from a stable, read-only snapshot. A callback must return exactly
the number of bytes requested. A short read aborts the scan. The profile
must supply an expected nonzero container identifier and first volume
object number. The library neither discovers nor prints an identity.

The scanner validates block zero, walks the whole descriptor ring, skips
torn descriptor candidates and checks the newest intact candidate. A
newer candidate with inconsistent geometry or invalid maps fails closed.
Equal highest transaction numbers are ambiguous. A historical first
transaction is allowed, but a live checkpoint must be at least transaction
two. The scanner verifies map continuity and termination, the active data
span, mapping bounds, unique object numbers, nonoverlap, and the references
to the space manager and reaper. A failure leaves the result unchanged.

This subset expects a version-two container, no extra feature bits, a
contiguous descriptor area starting at block one, and an immediately
following data ring. It supports up to 4,096 descriptor slots, 16 map blocks
in a checkpoint and 16 contiguous blocks per mapping. It uses about 38 KiB
of automatic workspace for a bounded host scan. A kernel integration should
provide its own scratch allocation. The checks do not traverse file trees,
verify mapped object payloads, validate the entire filesystem, authorize a
mount or establish durability.

### Generation accounting

The caller supplies bucket storage and initializes it before starting
workers. Each bucket spans 8,192 blocks. A single visit coalesces at most
seven adjacent dirty buckets per callback. A callback returning zero
acknowledges its sampled generations. A nonzero result stops the visit and
leaves that run pending. Earlier successful runs stay acknowledged.
A concurrent update remains dirty, and an older completion cannot overwrite
a newer one. Concurrent visitors can report the same range, so callbacks
must tolerate overlap. Do not resize, reinitialize or destroy the array while
a worker is active. Generation exhaustion returns an error and requires a
quiescent reset after outstanding work has been reconciled.

## Tests and provenance

[Checkpoint fixtures](tests/test_checkpoint.c) cover wrapped rings, stale
transactions, short reads, inconsistent candidates, invalid checksums and
overlapping mappings. [Range and generation tests](tests/test_storage.c)
compare 16,900 small ranges against a direct arithmetic oracle and exercise
boundary values, failed callbacks, concurrent updates and late completions.
The [writeback model](tests/test_commit_model.c) covers foreground priority,
copy-on-write work, bounded background yields, error propagation and a
four-thread threshold race. Its counters describe a simulation. No timings
or acceptance results for production storage are implied.

See [SOURCES.md](SOURCES.md) for the origin and license of each component.
