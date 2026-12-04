#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Fix 273b: tools/diag.py against a local stand-in for the console's /api/diag.

  python3 tools/check-diag-py.py

(a) the text check matches the console's (printable ASCII, tab, CR, LF, 16 KiB);
(b) --title names diag-<UPPER>.txt and refuses anything but 8 hex digits;
(c) status and write over HTTP: the X-Key header, the scope, and a text with '+', '&', '%', '#'
    and line breaks arrives exactly as written once the console's Unescaped() decodes it
    ('+' in the body would be a space there, so it must be sent as %2B).
"""
import http.server
import importlib.util
import json
import pathlib
import sys
import threading
import urllib.parse

HERE = pathlib.Path(__file__).resolve().parent


def load_diag():
    spec = importlib.util.spec_from_file_location('diag_tool', HERE / 'diag.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def console_unescaped(text):
    """web_settings.cpp's Unescaped(): %XX decoded, '+' is a space."""
    out, i = [], 0
    while i < len(text):
        c = text[i]
        if c == '%' and i + 2 < len(text) and all(ch in '0123456789abcdefABCDEF' for ch in text[i + 1:i + 3]):
            out.append(chr(int(text[i + 1:i + 3], 16)))
            i += 3
        else:
            out.append(' ' if c == '+' else c)
            i += 1
    return ''.join(out)


def console_parameter(body, name):
    for part in body.split('&'):
        if part.startswith(name + '='):
            return part[len(name) + 1:]
    return ''


def main():
    diag = load_diag()
    failures = []

    def expect(ok, what):
        if not ok:
            failures.append(what)

    expect(diag.valid_text('gpu-api on\r\n\t# x\n') is None, '(a) printable ASCII, tab, CR, LF pass')
    expect(diag.valid_text('a' * 16384) is None and diag.valid_text('a' * 16385), '(a) 16 KiB passes, one more fails')
    expect(diag.valid_text('café') and diag.valid_text('\x01') and diag.valid_text('\x7f'),
           '(a) non-ASCII and control characters are refused')
    expect(diag.file_name(None) == 'diag.txt' and diag.file_name('4d53085b') == 'diag-4D53085B.txt',
           '(b) file names')
    try:
        diag.file_name('4D53085')
        failures.append('(b) a 7-digit title must be refused')
    except SystemExit:
        pass

    seen = {}

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def _answer(self, code, payload):
            data = json.dumps(payload).encode()
            self.send_response(code)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def do_GET(self):
            if self.headers.get('X-Key') != 'abc123':
                return self._answer(403, {'error': 'key'})
            self._answer(200, {'title': '4D53085B', 'generation': 3, 'lines_per_min': 240, 'all_off': '',
                               'files': {'diag.txt': {'present': True, 'text': 'mark 1\n'}},
                               'probes': [], 'aliases': []})

        def do_POST(self):
            body = self.rfile.read(int(self.headers.get('Content-Length', '0'))).decode('ascii')
            seen['key'] = self.headers.get('X-Key')
            seen['scope'] = console_unescaped(console_parameter(body, 'scope'))
            seen['text'] = console_unescaped(console_parameter(body, 'text'))
            self._answer(200, {'ok': True, 'file': 'diag.txt', 'result': 'written'})

    server = http.server.HTTPServer(('127.0.0.1', 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    diag.WEB_PORTS = [server.server_address[1]]
    web = diag.Web('127.0.0.1', 'abc123')
    status = web.status()
    expect(status and status['title'] == '4D53085B' and status['files']['diag.txt']['text'] == 'mark 1\n',
           '(c) status over HTTP with the key')
    text = 'readback-keys a+b & c%20d # e\nfence-wait spin\n'
    expect(web.write('4d53085b', text) == 'written', '(c) the write is answered')
    expect(seen.get('key') == 'abc123', '(c) the X-Key header is sent')
    expect(seen.get('scope') == '4d53085b', '(c) the scope arrives')
    expect(seen.get('text') == text, f"(c) the text arrives exactly: {seen.get('text')!r}")
    bad = diag.Web('127.0.0.1', 'wrong')
    try:
        bad.status()
        failures.append('(c) a refused key must stop with a message')
    except SystemExit as stop:
        expect('403' in str(stop), '(c) a refused key names 403')
    server.shutdown()

    for f in failures:
        print('FAIL:', f)
    if failures:
        print(f'check-diag-py: {len(failures)} failures')
        return 1
    print('check-diag-py: all checks passed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
