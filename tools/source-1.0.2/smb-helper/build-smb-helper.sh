#!/usr/bin/env bash
# TrinityX360 fix 251 (issue #89): build smb-helper.elf, the network-share helper, reproducibly from
# the pinned libsmb2 commit (manifest.json) and our MIT helper_main.c + smb_protocol.h.
#
# LICENCE: libsmb2 is LGPL-2.1-or-later (some of its files: public domain, RFC 4634, RSA MD4; see
# manifest.json). The PS5 build links the payload SDK's crt (GPL-3.0-or-later), so the built ELF is
# GPL-3.0-or-later as a whole, like lapy.elf. It is a SEPARATE program, bundled at /app0 and started
# through the local payload loader; it is never linked into eboot.bin. See NOTICE.md.
#
# Usage:
#   build-smb-helper.sh <ps5-payload-sdk-dir> <output-dir>     the console's helper (CI)
#   build-smb-helper.sh --linux <output-dir> [libsmb2-dir]     a Linux build for the Samba host check
# libsmb2 is built without its CMake: the sources listed in lib/sources.cmake at the pin, our own
# config.h (config-ps5/ or config-linux/), NTLMSSP only (no Kerberos, QUIC, RDMA or OpenSSL).
# SMB_HELPER_VERSION (fix 254g): the app's version label (CI: build/src102/VERSION), put into the
# build string the helper sends at HELLO, so the eboot's "helper connected (...)" line tells which
# build's helper answered (one left running by an earlier image keeps serving for 60 s after it).
set -euo pipefail

version=${SMB_HELPER_VERSION:-}
if [ -n "$version" ] && ! [[ "$version" =~ ^[A-Za-z0-9._+-]{1,64}$ ]]; then
  echo "smb-helper: FAIL SMB_HELPER_VERSION must be 1-64 of A-Z a-z 0-9 . _ + - (got: $version)" >&2
  exit 1
fi

here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
repo=$(cd -- "$here/../../.." && pwd)
mode=ps5
if [ "${1:-}" = "--linux" ]; then
  mode=linux
  shift
  out=${1:?output dir}
  source_dir=${2:-}
else
  sdk=${1:?ps5-payload-sdk dir}
  out=${2:?output dir}
  source_dir=
fi

REPO_URL=$(python3 -I -c 'import json,sys;print(json.load(open(sys.argv[1]))["upstream"]["libsmb2"]["repo"])' "$here/manifest.json")
PIN=$(python3 -I -c 'import json,sys;print(json.load(open(sys.argv[1]))["upstream"]["libsmb2"]["commit"])' "$here/manifest.json")

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
if [ -n "$source_dir" ]; then
  src=$source_dir
else
  echo "smb-helper: cloning $REPO_URL @ $PIN"
  git clone --quiet "$REPO_URL" "$work/libsmb2"
  git -C "$work/libsmb2" checkout --quiet "$PIN"
  src=$work/libsmb2
fi
got=$(git -C "$src" rev-parse HEAD)
if [ "$got" != "$PIN" ]; then
  echo "smb-helper: FAIL pinned commit mismatch: wanted $PIN got $got" >&2
  exit 1
fi

sources=$(python3 -I - "$src/lib/sources.cmake" <<'PY'
import re, sys
text = open(sys.argv[1]).read()
m = re.search(r'set\(SMB2_CORE_SOURCES(.*?)\)', text, re.S)
if not m:
    sys.exit("no SMB2_CORE_SOURCES in sources.cmake")
print(' '.join(m.group(1).split()))
PY
)

short=${PIN:0:12}
defines=(-DHAVE_CONFIG_H "-D_U_=__attribute__((unused))")
if [ "$mode" = ps5 ]; then
  cc="$sdk/bin/prospero-clang"
  test -x "$cc" || { echo "smb-helper: FAIL no prospero-clang in $sdk" >&2; exit 1; }
  config="$here/config-ps5"
  # The console's libc is FreeBSD's: it has readv, writev and getlogin_r, so libsmb2's NEED_*
  # stand-ins stay off (compat.c only has the headers for them on the platforms that need them).
  cflags=(-O2 -Wall -Wno-unused-parameter)
else
  cc=${CC:-cc}
  config="$here/config-linux"
  cflags=(-O2 -g -Wall -Wno-unused-parameter -D_GNU_SOURCE)
fi
includes=(-I"$config" -I"$src/include" -I"$src/include/smb2" -I"$src/lib")

mkdir -p "$work/obj"
objects=()
for file in $sources; do
  obj="$work/obj/${file%.c}.o"
  "$cc" "${cflags[@]}" "${defines[@]}" "${includes[@]}" -c "$src/lib/$file" -o "$obj"
  objects+=("$obj")
done
echo "smb-helper: libsmb2 built ($(echo $sources | wc -w) files)"

build_label="smb-helper libsmb2-$short (TrinityX360 fix 251)"
if [ -n "$version" ]; then
  build_label="smb-helper libsmb2-$short (TrinityX360 v$version, fix 251)"
fi
echo "smb-helper: build string: $build_label"
"$cc" "${cflags[@]}" -I"$here" "${includes[@]}" \
  "-DTXSM_HELPER_BUILD=\"$build_label\"" "-DTXSM_LIBRARY=\"libsmb2 $short\"" \
  -c "$here/helper_main.c" -o "$work/obj/helper_main.o"
mkdir -p "$out"
elf_name=smb-helper.elf
[ "$mode" = linux ] && elf_name=smb-helper-linux
"$cc" "${cflags[@]}" "$work/obj/helper_main.o" "${objects[@]}" -o "$out/$elf_name"

python3 -I - "$out/$elf_name" <<'PY'
import sys
with open(sys.argv[1], 'rb') as f:
    assert f.read(4) == b'\x7fELF', "output is not ELF"
print("smb-helper: ELF ok")
PY

if [ "$mode" = ps5 ]; then
  mkdir -p "$out/smb-helper"
  cp "$out/$elf_name" "$out/smb-helper/$elf_name"
  cp "$repo/licenses/LIBSMB2-LGPL-2.1.txt" "$out/smb-helper/LIBSMB2-LGPL-2.1.txt"
  cp "$repo/licenses/LIBSMB2-COPYING.txt" "$out/smb-helper/LIBSMB2-COPYING.txt"
  cp "$here/manifest.json" "$out/smb-helper/smb-helper-manifest.json"
  cp "$here/NOTICE.md" "$out/smb-helper/NOTICE.md"
  sha=$(python3 -I -c 'import hashlib,sys;print(hashlib.sha256(open(sys.argv[1],"rb").read()).hexdigest())' "$out/$elf_name")
  python3 -I - "$out/smb-helper/built-manifest.json" "$PIN" "$sha" <<'PY'
import json, sys
json.dump({"component": "smb-helper.elf", "upstream_commit": sys.argv[2], "elf_sha256": sys.argv[3],
           "license": "GPL-3.0-or-later as a whole (payload SDK crt); libsmb2 LGPL-2.1-or-later; helper_main.c MIT",
           "deployment": "bundled at /app0/smb-helper.elf; streamed to the local elfldr by the eboot when a network share is used; not linked into eboot.bin"},
          open(sys.argv[1], "w"), indent=2)
print("smb-helper: wrote", sys.argv[1], "sha256", sys.argv[3])
PY
fi
echo "smb-helper: done -> $out/$elf_name"
