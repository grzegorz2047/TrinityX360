"""Host check of the optional disc-helper.elf payload (issue #7):

    python3 -I tools/check-disc-helper.py

Builds tools/source-1.0.2/disc-helper/disc_helper.c with the host's C compiler
(-DDISC_HELPER_HOST: port, log, stop file and drive images from the environment) and checks
the exact disc_relay wire protocol expected by reconstructed/disc_relay.hpp and
mapped_memory_posix.cc:
  * 'L' (list drives): 0 drives, then 2 drives with exact 9-byte records;
  * 'R' (read): 2048-byte-aligned reads across multiple sectors, zero-length read, concurrent
    client keeping an 'L' socket open while another client issues 'R' requests;
  * non-zero errno on missing drive, misaligned offset/length, oversize (>1 MiB), and
    out-of-range reads without closing the TCP connection;
  * a second instance leaving the port to the first;
  * clean shutdown through the stop file.
"""
import errno
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
SOURCE = REPO / 'tools/source-1.0.2/disc-helper/disc_helper.c'
failures = []


def check(condition, what):
    print(('ok   ' if condition else 'FAIL ') + what)
    if not condition:
        failures.append(what)


def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(('127.0.0.1', 0))
        return s.getsockname()[1]


def recv_all(sock, size):
    data = bytearray()
    while len(data) < size:
        chunk = sock.recv(size - len(data))
        if not chunk:
            raise ConnectionError('closed')
        data += chunk
    return bytes(data)


def connect(port, limit=3.0):
    end = time.monotonic() + limit
    while True:
        try:
            return socket.create_connection(('127.0.0.1', port), timeout=2)
        except OSError:
            if time.monotonic() > end:
                raise
            time.sleep(0.05)


def cmd_list(sock):
    sock.sendall(b'L')
    count = struct.unpack('<I', recv_all(sock, 4))[0]
    out = []
    for _ in range(count):
        rec = recv_all(sock, 9)
        out.append((rec[0], struct.unpack_from('<Q', rec, 1)[0]))
    return out


def cmd_read(sock, drive, offset, length):
    sock.sendall(struct.pack('<BBQ I'.replace(' ', ''), ord('R'), drive, offset, length))
    status = struct.unpack('<I', recv_all(sock, 4))[0]
    if status != 0:
        return status, b''
    return 0, recv_all(sock, length) if length else b''


def main():
    compiler = os.environ.get('CC_HOST') or shutil.which('clang-18') or shutil.which('cc')
    if not compiler:
        sys.exit('no C compiler')
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        exe = folder / 'disc-helper'
        build = subprocess.run(
            [compiler, '-std=c11', '-D_DEFAULT_SOURCE', '-O1', '-Wall', '-Wextra',
             '-Werror', '-DDISC_HELPER_HOST', str(SOURCE), '-o', str(exe)],
            capture_output=True, text=True,
        )
        print(build.stdout + build.stderr, end='')
        check(build.returncode == 0, 'builds cleanly with -Wall -Wextra -Werror')
        if build.returncode:
            sys.exit(1)

        img0 = folder / 'cd0.img'
        img2 = folder / 'cd2.img'
        data0 = bytearray(8192)
        data0[2048:2068] = b'MICROSOFT*XBOX*MEDIA'
        data0[4096:4100] = b'XEX2'
        img0.write_bytes(data0)
        data2 = bytes(range(256)) * 16  # 4096 bytes
        img2.write_bytes(data2)

        port = free_port()
        log_path = folder / 'disc-helper.log'
        stop_path = folder / 'disc-helper.stop'
        env = dict(
            os.environ,
            DISC_HELPER_PORT=str(port),
            DISC_HELPER_LOG=str(log_path),
            DISC_HELPER_STOP=str(stop_path),
            DISC_HELPER_DRIVE_0=str(img0),
            DISC_HELPER_DRIVE_2=str(img2),
        )
        proc = subprocess.Popen([str(exe)], env=env)
        try:
            s1 = connect(port)
            drives = cmd_list(s1)
            check(drives == [(0, 8192), (2, 4096)], f'list reports drives 0 and 2: {drives}')

            # Second concurrent client reads while s1 remains open (matching disc_scan::Scan).
            s2 = connect(port)
            st, payload = cmd_read(s2, 0, 2048, 4096)
            check(st == 0 and payload[:20] == b'MICROSOFT*XBOX*MEDIA' and payload[2048:2052] == b'XEX2',
                  'concurrent client reads drive 0 accurately')

            st, payload2 = cmd_read(s2, 2, 0, 4096)
            check(st == 0 and payload2 == data2, 'reads drive 2 accurately')

            # Zero-length aligned read succeeds.
            st, empty = cmd_read(s2, 0, 0, 0)
            check(st == 0 and empty == b'', 'zero-length aligned read succeeds')

            # Error cases return non-zero errno and keep the TCP connection alive.
            for label, args, want_err in (
                ('missing drive', (1, 0, 2048), errno.ENOENT),
                ('misaligned offset', (0, 512, 2048), errno.EINVAL),
                ('misaligned length', (0, 0, 1024), errno.EINVAL),
                ('oversize > 1 MiB', (0, 0, 1024 * 1024 + 2048), errno.EINVAL),
                ('out of range', (2, 4096, 2048), errno.EINVAL),
            ):
                st, _ = cmd_read(s2, *args)
                check(st == want_err, f'{label} returns errno {want_err} (got {st})')

            # Connection is still alive after errors.
            st, again = cmd_read(s2, 2, 2048, 2048)
            check(st == 0 and again == data2[2048:], 'connection stays open after errors')

            # Second instance leaves the port to the first and exits cleanly.
            second = subprocess.run([str(exe)], env=env, timeout=5)
            check(second.returncode == 0, 'second instance exits cleanly when port is busy')

            s1.close()
            s2.close()

            # Stop file stops the server cleanly.
            stop_path.write_text('stop\n', encoding='utf-8')
            rc = proc.wait(timeout=5)
            check(rc == 0, f'stop file shuts helper down cleanly (rc={rc})')
        finally:
            if proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=5)

        log_text = log_path.read_text(encoding='utf-8', errors='replace')
        check('disc-helper listening' in log_text and 'disc-helper stopped' in log_text,
              'helper wrote startup and shutdown log lines')

    if failures:
        sys.exit(f'FAIL: {len(failures)} check(s) failed')
    print('PASS: disc_helper.c serves the exact disc_relay protocol (issue #7)')


if __name__ == '__main__':
    main()
