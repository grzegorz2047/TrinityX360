# Reconstructed headers (not the author's code)

PS5X360 1.0.0/1.0.2 sources include these headers, but no published source drop contains
them (they lived in the author's unpublished `build/` folders: `ui-kinect-20261020`,
`disc-20261015`, `kinect-relay-20261015`, `dual-renderer`, ...). Each file here declares only
what the published sources use, written from those uses, and the behaviour is the smallest
safe one. Features behind them do not work like the official 1.0.2 (see docs/SOURCE-1.0.2.md).

Exception: `xbox360ps5/usb_kinect.hpp` (fix 44, `kinect-relay-20261015`) is written from the official
executable's own code (the USB Kinect and relay paths, va 0x746510-0x7481e4) and the package's
`native/kinect/kinect_tracker.c`, with the official log lines, so it does what the official one does;
`tools/check-kinect-usb.cpp` drives it with a fake relay and a simulated camera.

Exception: `disc_relay.hpp` and `disc_scan.hpp` (issue #7, `disc-20261015`) are written from the
official executable's own code (va 0x1c8a80-0x1c9920 and 0x22faf0-0x2347a4): direct `/dev/cd0`–`/dev/cd7`
access (`DIOCGMEDIASIZE`, `DIOCGSECTORSIZE == 2048`), the `disc-helper.elf` TCP relay client on
`127.0.0.1:9302` (`L`/`R`), GDFX scanning at the 4 Xbox 360 partition offsets, ISO-9660 (including
multi-extent files > 4 GiB) and UDF (1.02–2.01, rejecting metadata partitions and fragmented `.iso`
files), pressed Xbox 360 disc detection (`"original"`), `PS5X360-DISC 1` descriptor writing and
`default.xex` header extraction, with an optional standalone `tools/source-1.0.2/disc-helper/disc_helper.c`
payload; `tools/check-disc-drive.cpp` and `tools/check-disc-helper.py` check both on the host.

Exception: `xbox360ps5/tab_bar.hpp` is this repository's own code, not a reconstruction: the tab bar
and its pad that the library's game sheet (fix 109, `launcher.cpp`) and the in-game guide (fix 115,
`canary_game_main.cpp`) share. It lives here, copied into every assembled tree, rather than in either
fix's patch, so neither fix depends on the other's number; its branches add the same bytes.
`tools/check-dlc-remove.cpp` checks its layout and its pad.
