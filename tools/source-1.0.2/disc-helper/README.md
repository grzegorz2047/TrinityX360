# `disc-helper.elf` (optional disc drive relay payload)

Optional standalone PS5 payload (`disc_helper.c`) for issue #7.

When TrinityX360 runs unsandboxed (or after jailbreak elevation), `disc_scan.hpp` and
`mapped_memory_posix.cc` open `/dev/cd0`–`/dev/cd7` directly and this payload is not
needed. When the title runs inside the PS5 sandbox and cannot open `/dev/cd*` directly,
send `disc-helper.elf` to `elfldr` on port `9021`; it listens on `127.0.0.1:9302` and
serves the exact `disc_relay` protocol (`L` list drives, `R` 2048-byte-aligned reads up to
1 MiB) expected by `reconstructed/disc_relay.hpp` and `mapped_memory_posix.cc`.

## Controls on the console

- Log file: `/data/disc-helper.log`
- Stop trigger: create `/data/disc-helper.stop` (checked every 250 ms)
- Single instance: if port `9302` is already bound, a second instance exits cleanly.

## Host check

`python3 -I tools/check-disc-helper.py` compiles `disc_helper.c` with `-DDISC_HELPER_HOST`
and exercises `L`, `R`, concurrent clients, invalid/misaligned requests, out-of-range
reads, single-instance bind, and the stop file against synthetic disc images.
