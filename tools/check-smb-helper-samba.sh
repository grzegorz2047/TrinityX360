#!/usr/bin/env bash
# Host check for TrinityX360 fixes 250-251 (issue #89): the network-share helper end to end.
#   bash tools/check-smb-helper-samba.sh <assembled tree>
# Builds smb-helper for Linux from the pinned libsmb2 (build-smb-helper.sh --linux), starts Samba on
# 127.0.0.1:4445 with a test share (signing required, as on Windows 11) holding a 64 MiB image, a
# GOD-like data file and an extracted game, and runs tools/check-smb-helper-samba.cpp: the eboot's
# real NetFs and HelperLink against the real helper (wrong password, missing share, missing server,
# whole-image read compared byte for byte, the helper killed and replaced halfway, no password in
# the log).
# Needs Linux, smbd/smbpasswd, sudo, git and a C/C++ compiler. Without Samba it skips, unless
# TXSM_SAMBA_REQUIRED=1 (source-fix-checks.yml installs Samba and sets it).
set -euo pipefail
tree=$(cd -- "${1:?assembled tree}" && pwd)
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)

if [[ $(uname -s) != Linux ]] || ! command -v smbd >/dev/null || ! command -v smbpasswd >/dev/null ||
   ! sudo -n true 2>/dev/null; then
  if [[ ${TXSM_SAMBA_REQUIRED:-} == 1 ]]; then
    echo "check-smb-helper-samba: FAIL Samba (smbd, smbpasswd) and sudo are required here" >&2
    exit 1
  fi
  echo "check-smb-helper-samba: skip (needs Linux, Samba and sudo)"
  exit 0
fi
if [[ ! -f $tree/include/xbox360ps5/net_fs_link.hpp ]]; then
  echo "check-smb-helper-samba: skip (fix 250 left out of this tree)"
  exit 0
fi

work=$(mktemp -d)
cleanup() {
  # smbd runs in a session of its own (setsid below): stopping it, or smbd stopping its process
  # group, never reaches this script or run-fix-checks.sh (it once ended the CI step with 143).
  # It is stopped by its pid file, never by pkill -f (which also matches the sudo running it).
  sudo pkill -CONT smbd 2>/dev/null || true  # fix 254b's check freezes it for a while
  for pidfile in "$work"/run/*.pid; do
    [[ -f $pidfile ]] && sudo kill "$(sudo cat "$pidfile")" 2>/dev/null || true
  done
  sleep 1
  # A helper the check left running (its process name, which no other process has).
  pkill -x smb-helper-linu 2>/dev/null || true
  sudo rm -rf "$work"
}
trap cleanup EXIT

# The helper, built as the console's is (same sources, same pinned libsmb2), for Linux.
echo "check-smb-helper-samba: building the helper for Linux"
# Fix 254g: a version label that could break the build string is refused before anything is built.
if SMB_HELPER_VERSION='bad"label' bash "$repo/tools/source-1.0.2/smb-helper/build-smb-helper.sh" --linux "$work/bad" \
     >/dev/null 2>&1; then
  echo "FAIL check-smb-helper-samba: build-smb-helper.sh took SMB_HELPER_VERSION='bad\"label'"
  exit 1
fi
# The label check-smb-helper-samba.cpp expects in the "helper connected (...)" line.
SMB_HELPER_VERSION=9.9.9-check-254g \
  timeout 600 bash "$repo/tools/source-1.0.2/smb-helper/build-smb-helper.sh" --linux "$work/bin"

# The share: deterministic contents the check compares against.
share="$work/share"
mkdir -p "$share/God/4D5307E6/00007000/ABCDEF0123456789.data" "$share/Xex Game"
python3 -I - "$share" <<'PY'
import hashlib, os, sys
root = sys.argv[1]
def blob(seed, size):
    out = bytearray()
    counter = 0
    while len(out) < size:
        out += hashlib.sha256(seed + counter.to_bytes(8, 'little')).digest()
        counter += 1
    return bytes(out[:size])
open(os.path.join(root, 'game.iso'), 'wb').write(blob(b'iso', 64 << 20))
open(os.path.join(root, 'God/4D5307E6/00007000/ABCDEF0123456789'), 'wb').write(b'LIVE' + blob(b'hdr', 0xB000 - 4))
open(os.path.join(root, 'God/4D5307E6/00007000/ABCDEF0123456789.data/Data0000'), 'wb').write(blob(b'god', 3 << 20 | 12345))
open(os.path.join(root, 'Xex Game/default.xex'), 'wb').write(b'XEX2' + blob(b'xex', 4092))
open(os.path.join(root, 'stall.bin'), 'wb').write(blob(b'stall', 8 << 20))
PY

user=$(id -un)
password="Tx-$(head -c 12 /dev/urandom | od -An -tx1 | tr -d ' \n')"
mkdir -p "$work/run" "$work/lock" "$work/state" "$work/cache" "$work/private" "$work/log"
cat > "$work/smb.conf" <<EOF
[global]
  workgroup = WORKGROUP
  server role = standalone server
  smb ports = 4445
  interfaces = lo
  bind interfaces only = yes
  disable netbios = yes
  pid directory = $work/run
  lock directory = $work/lock
  state directory = $work/state
  cache directory = $work/cache
  private dir = $work/private
  ncalrpc dir = $work/run/ncalrpc
  log file = $work/log/smbd.log
  passdb backend = tdbsam:$work/private/passdb.tdb
  server min protocol = SMB2_10
  server signing = mandatory
  map to guest = never
  load printers = no
  printing = bsd
  printcap name = /dev/null
[games]
  path = $share
  read only = yes
  browseable = yes
  valid users = $user
EOF
echo "check-smb-helper-samba: starting Samba on 127.0.0.1:4445"
printf '%s\n%s\n' "$password" "$password" | timeout 60 sudo smbpasswd -c "$work/smb.conf" -s -a "$user" >/dev/null
# setsid gives smbd a session and process group of its own; --no-process-group keeps it from
# making another (it fails, "Failed to create session", when it already leads one).
sudo setsid smbd --foreground --no-process-group --configfile="$work/smb.conf" > "$work/log/stdout.log" 2>&1 < /dev/null &
for _ in $(seq 1 100); do
  if (exec 3<>/dev/tcp/127.0.0.1/4445) 2>/dev/null; then break; fi
  sleep 0.1
done
if ! (exec 3<>/dev/tcp/127.0.0.1/4445) 2>/dev/null; then
  echo "check-smb-helper-samba: FAIL smbd did not start" >&2
  cat "$work/log/"*.log >&2 || true
  exit 1
fi

cxx=${CXX:-c++}
"$cxx" -std=c++20 -O1 -g -pthread -Wall -I"$tree/include" "$repo/tools/check-smb-helper-samba.cpp" \
  -o "$work/bin/check-smb-helper-samba"
status=0
echo "check-smb-helper-samba: running the check"
timeout 360 "$work/bin/check-smb-helper-samba" "$work/bin/smb-helper-linux" 127.0.0.1:4445 games "$user" "$password" "$share" ||
  status=$?
if [[ $status != 0 ]]; then
  echo "--- smbd log" >&2
  sudo tail -n 80 "$work/log/smbd.log" >&2 || true
fi
exit $status
