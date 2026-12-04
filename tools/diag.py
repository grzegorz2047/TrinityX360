#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Fix 273b: read and write the console's diag.txt (runtime diagnostics, fix 273).

    python3 tools/diag.py --host <console> show
    python3 tools/diag.py --host <console> set "gpu-api on stages" [--title 4D53085B]
    python3 tools/diag.py --host <console> add "mark 1" [--title 4D53085B]
    python3 tools/diag.py --host <console> clear [--title 4D53085B]

`set` replaces the file's text (`\\n` in the argument is a line break), `add` appends one line,
`clear` deletes the file. --title works on diag-<ID>.txt instead of diag.txt.

Through the settings page's server (/api/diag, ports 8360-8367) with the key shown on the
television (--key, or read over FTP from the data root's web-settings.key). When the page is off,
through FTP (port 2121) directly. The console's host may also come from TRINITYX360_HOST.
Texts are checked as the console checks them (printable ASCII, tab, CR, LF; at most 16 KiB).
"""
import argparse
import ftplib
import io
import json
import os
import re
import sys
import urllib.error
import urllib.parse
import urllib.request

DATA_ROOT = '/data/homebrew/PPSA83600'
FTP_PORT = 2121
WEB_PORTS = range(8360, 8368)
MAX_TEXT = 16 * 1024


def valid_text(text):
    """None when the console would accept the text, else the reason."""
    if len(text.encode('ascii', 'replace')) > MAX_TEXT:
        return f'longer than {MAX_TEXT} bytes'
    for c in text:
        if not (' ' <= c <= '~' or c in '\t\r\n'):
            return f'character {c!r} is not printable ASCII'
    return None


def file_name(title):
    if not title:
        return 'diag.txt'
    if not re.fullmatch(r'[0-9A-Fa-f]{8}', title):
        raise SystemExit(f'--title wants 8 hex digits, got {title!r}')
    return f'diag-{title.upper()}.txt'


class Ftp:
    def __init__(self, host):
        self.host = host

    def _connect(self):
        ftp = ftplib.FTP()
        ftp.connect(self.host, FTP_PORT, timeout=15)
        ftp.login()
        return ftp

    def read(self, name):
        data = io.BytesIO()
        ftp = self._connect()
        try:
            ftp.retrbinary(f'RETR {DATA_ROOT}/{name}', data.write)
        except ftplib.error_perm:
            return None
        finally:
            ftp.quit()
        return data.getvalue().decode('ascii', 'replace')

    def write(self, name, text):
        ftp = self._connect()
        try:
            if text:
                # Atomic as the web route is: a .tmp, then a rename over the file.
                ftp.storbinary(f'STOR {DATA_ROOT}/{name}.tmp', io.BytesIO(text.encode('ascii')))
                try:
                    ftp.delete(f'{DATA_ROOT}/{name}')
                except ftplib.error_perm:
                    pass
                ftp.rename(f'{DATA_ROOT}/{name}.tmp', f'{DATA_ROOT}/{name}')
                return 'written'
            try:
                ftp.delete(f'{DATA_ROOT}/{name}')
                return 'deleted'
            except ftplib.error_perm:
                return 'absent'
        finally:
            ftp.quit()


class Web:
    def __init__(self, host, key):
        self.host = host
        self.key = key
        self.port = None

    def _url(self, port):
        return f'http://{self.host}:{port}/api/diag'

    def status(self):
        ports = [self.port] if self.port else list(WEB_PORTS)
        for port in ports:
            request = urllib.request.Request(self._url(port), headers={'X-Key': self.key})
            try:
                with urllib.request.urlopen(request, timeout=5) as answer:
                    self.port = port
                    return json.loads(answer.read().decode('utf-8'))
            except urllib.error.HTTPError as error:
                if error.code == 403:
                    raise SystemExit('the console refused the key (403): give --key as shown on the television')
                if error.code == 404:
                    raise SystemExit('this build has no /api/diag (fix 273b); use --ftp')
            except (urllib.error.URLError, OSError):
                continue
        return None

    def write(self, title, text):
        if not self.port and self.status() is None:
            return None
        body = urllib.parse.urlencode({'scope': title or '', 'text': text}, quote_via=urllib.parse.quote)
        request = urllib.request.Request(self._url(self.port), data=body.encode('ascii'), method='POST',
                                         headers={'X-Key': self.key,
                                                  'Content-Type': 'application/x-www-form-urlencoded'})
        try:
            with urllib.request.urlopen(request, timeout=10) as answer:
                return json.loads(answer.read().decode('utf-8')).get('result')
        except urllib.error.HTTPError as error:
            raise SystemExit(f'the console answered {error.code}: {error.read().decode("utf-8", "replace")}')


def show_status(status, title):
    print(f"title {status.get('title') or '(launcher)'}, generation {status.get('generation')}, "
          f"lines per minute {status.get('lines_per_min')}" +
          (f", all off from {status['all_off']}" if status.get('all_off') else ''))
    for name, entry in status.get('files', {}).items():
        print(f'--- {name}' + ('' if entry.get('present') else ' (absent)'))
        if entry.get('text'):
            print(entry['text'].rstrip('\n'))
    print('--- probes')
    for p in status.get('probes', []):
        state = 'ON ' if p['on'] else 'off'
        extra = []
        if p.get('words'):
            extra.append(f"words '{p['words']}'")
        if p.get('for_left') is not None:
            extra.append(f"{p['for_left']} s left")
        if p.get('expired'):
            extra.append('expired')
        if p.get('all_off'):
            extra.append('all off')
        if p.get('from'):
            extra.append(p['from'])
        print(f"  {state} {p['name']:<14} {p['kind']:<9} fix {p['fix']:<5} {'; '.join(extra)}")
    used = [a for a in status.get('aliases', []) if a.get('diag')]
    print('--- switch aliases from diag files' + ('' if used else ': none'))
    for a in used:
        print(f"  {a['name']}: {a['text']!r} ({a['from']})")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--host', default=os.environ.get('TRINITYX360_HOST'), help='the console (or TRINITYX360_HOST)')
    parser.add_argument('--key', help='the settings page key shown on the television')
    parser.add_argument('--ftp', action='store_true', help='through FTP only, not the web page')
    parser.add_argument('command', choices=['show', 'set', 'add', 'clear'])
    parser.add_argument('text', nargs='?', default='')
    parser.add_argument('--title', help='diag-<ID>.txt instead of diag.txt')
    args = parser.parse_args()
    if not args.host:
        parser.error('--host (or TRINITYX360_HOST) is needed')
    name = file_name(args.title)
    ftp = Ftp(args.host)
    web = None
    if not args.ftp:
        key = args.key
        if not key:
            try:
                key = (ftp.read('web-settings.key') or '').strip()
            except (OSError, ftplib.Error):
                key = ''
        if key:
            web = Web(args.host, key.lower())

    if args.command == 'show':
        status = web.status() if web else None
        if status is not None:
            show_status(status, args.title)
        else:
            text = ftp.read(name)
            print(f'--- {name} (over FTP; the web page is off)' + ('' if text is not None else ' (absent)'))
            if text:
                print(text.rstrip('\n'))
        return 0

    if args.command == 'set':
        text = args.text.replace('\\n', '\n')
        if text and not text.endswith('\n'):
            text += '\n'
    elif args.command == 'add':
        if not args.text or '\n' in args.text or '\\n' in args.text:
            parser.error('add takes one line')
        status = web.status() if web else None
        if status is not None:
            current = status.get('files', {}).get(name, {}).get('text', '')
            if args.title and name not in status.get('files', {}):
                current = ftp.read(name) or ''
        else:
            current = ftp.read(name) or ''
        if current and not current.endswith('\n'):
            current += '\n'
        text = current + args.text + '\n'
    else:
        text = ''
    reason = valid_text(text)
    if reason:
        raise SystemExit(f'not sent: {reason}')
    result = web.write(args.title, text) if web else None
    how = 'web page'
    if result is None:
        result = ftp.write(name, text)
        how = 'FTP'
    print(f'{name}: {result} ({how}); the console reads it within a second')
    return 0


if __name__ == '__main__':
    sys.exit(main())
