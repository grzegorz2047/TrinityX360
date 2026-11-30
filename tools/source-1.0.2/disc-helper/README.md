# `disc-helper.elf` (optional disc drive relay test payload)

Optional standalone PS5 **test** payload (`disc_helper.c`) for fix 237 (issue #7). It is
built as a CI artifact by `build-source-1.0.2.yml` (like `kinect-fake-relay.elf`) and is
**not** shipped in release packages.

When a sandboxed title cannot open `/dev/cd0`–`/dev/cd7` directly, send `disc-helper.elf`
to `elfldr` on port `9021`. The payload listens on `127.0.0.1:9302` and serves the exact
`disc_relay` wire protocol (`L` list drives, `R` 2048-byte-aligned reads up to 1 MiB)
expected by `reconstructed/disc_relay.hpp` and `mapped_memory_posix.cc`.

> **Hardware status:** neither direct `/dev/cd*` access nor `disc-helper.elf` has been
> verified on PS5 console hardware with TrinityX360 yet (host-tested only).

## Eject safety & drive handles

FreeBSD `cd(4)` asserts `PR_PREVENT` while a `/dev/cdN` file descriptor is held open. To
avoid locking the eject button on a Disc Edition PS5 (`/dev/cd0`), `disc-helper.elf`
closes each `/dev/cdN` immediately after answering `L`, and closes any read handle as soon
as all clients disconnect or the drive has been idle for 2 s.

## Controls on the console

- Send to: `elfldr` on port `9021`
- Relay port: `127.0.0.1:9302`
- Log file: `/data/disc-helper.log` (a duplicate launch appends an `"already running"` line
  without truncating the active instance's log and exits cleanly)
- Stop trigger: create `/data/disc-helper.stop` (checked every 250 ms; any stale stop file
  from a previous stop is removed automatically on the next startup after `bind`/`listen`)

## Licence

The source file `disc_helper.c` is licensed under the MIT licence (`SPDX-License-Identifier: MIT`).
When compiled and linked against `ps5-payload-sdk` into `disc-helper.elf`, the resulting
binary as a whole is **GPL-3.0-or-later** (consistent with `docs/CREDITS.md` and
`lapy.elf`).

## Host check

`python3 -I tools/check-disc-helper.py` compiles `disc_helper.c` with `-DDISC_HELPER_HOST`
and checks `L`, `R`, concurrent clients, handle release after `L` / disconnect / idle,
error status persistence, duplicate launch logging, stale stop-file recovery, and clean
shutdown.
