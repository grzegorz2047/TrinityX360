# smb-helper.elf (fixes 250-251, issue #89): attribution, licence and corresponding source

TrinityX360 reads Xbox 360 games from a network share (SMB 2/3, a NAS or a PC) through a separate
helper program, `smb-helper.elf`. The SMB client inside it is **libsmb2**, which is licensed under the
**GNU LGPL 2.1 or later**. To keep TrinityX360's own `eboot.bin` under the MIT licence, libsmb2 is
**never linked into eboot.bin**: it runs only inside this helper.

## How the two programs work together

- The eboot (MIT) streams `/app0/smb-helper.elf` to the local payload loader (elfldr,
  `127.0.0.1:9021`) the first time a network share is used, then talks to it over `127.0.0.1:9369`
  with TrinityX360's own protocol (`smb_protocol.h`, MIT, documented in that header).
- The helper listens on the console's loopback only and exits 60 s after its last client left.
- The password of a share reaches the helper only in a MOUNT message and stays in its memory.
  The eboot keeps it in `network-shares.txt` on the console (owner-only), never in game paths, logs
  or bug-report files.

## Licences

| Part | Licence |
|---|---|
| `helper_main.c`, `smb_protocol.h`, `config-*/config.h`, `build-smb-helper.sh` (TrinityX360) | MIT |
| libsmb2 `lib/` and its non-DCE/RPC headers, at the pinned commit | LGPL-2.1-or-later (`licenses/LIBSMB2-LGPL-2.1.txt`, libsmb2's `COPYING` in `licenses/LIBSMB2-COPYING.txt`) |
| libsmb2 files with their own terms | `md5.c`, `aes_reference.c`, `portable-endian.h`: public domain; `md4c.c`: RSA Data Security, Inc. MD4 Message-Digest Algorithm (RFC 1320); SHA and HMAC code from RFC 4634 and RFC 2104; `smb2-ioctl.h`: MIT. Per file in `manifest.json`. |
| `smb-helper.elf` as a whole | GPL-3.0-or-later: it links the PS5 payload SDK's runtime (PS5_PayloadSDK, GPL-3.0-or-later), as `lapy.elf` does. Its libsmb2 part keeps LGPL-2.1-or-later. |

This product includes the RSA Data Security, Inc. MD4 Message-Digest Algorithm (in libsmb2).

libsmb2's DCE/RPC library (`libdcerpc/`, BSD-2) is not built into the helper.

## Corresponding source and relinking

- libsmb2: <https://github.com/sahlberg/libsmb2>, commit `306b5ddd8d6048d9d77e1ae194b12abe617f156e`
  (2026-12-01), used **unmodified**. A release attaches it in `PS5X360-<version>-toolchain-source.tar.xz`.
- The helper's own sources and build: `tools/source-1.0.2/smb-helper/` in this repository.
- Rebuild (and so relink with a modified libsmb2):

```sh
bash tools/source-1.0.2/smb-helper/build-smb-helper.sh <ps5-payload-sdk built at the build workflow's pin> <out-dir>
# -> <out-dir>/smb-helper.elf ; replace /app0/smb-helper.elf with it
```

Anyone may also run their own helper on `127.0.0.1:9369` that speaks `smb_protocol.h`.
