#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Fix 273 (xbox360ps5/diag_switch.hpp): the runtime diagnostics' hooks in the assembled tree.

  python3 tools/check-diag-sites.py --tree <assembled 1.0.2 tree>

Checks, over the title (src, platform, port, include, reconstructed) and the core's src:
  (a) every alias in kAliases has its site: AliasText("<name>" next to the old file's literal
      (XBOX360PS5_DATA_ROOT "/<file>"), so a diag line replaces exactly that read and the old read
      is still there when there is none;
  (b) no switch file escapes: every XBOX360PS5_DATA_ROOT "/<name>.txt" in the tree is an alias's
      file or on this check's allow-list (switches read once per start), so a new re-read switch
      cannot be added without its alias or a decision here;
  (c) every diag::Enabled/OneIn/Snapped/Line/Due/SetReporter/Words hook names an Id of the enum;
  (d) the lifecycle: Load, SetSink and Start in main, SetTitle in LoadGameConfigs, Stop() before
      each ShutdownLogging in canary_game_main.cpp and (fix 273d) in LoadExecLogged before every
      LoadExec, fix 276's exit included; nothing toggles gpu_diag::enabled from diag;
  (e) fix 273c: the test-only marker "xbox360ps5-diag-test-only" appears only inside an
      `#if defined(XBOX360PS5_DIAG_HEAP_NEW)` block (a compile-time test option), never in what a
      release compiles.
Skipped on a tree without fix 273, but fails when SOURCES.json lists it.
"""
import argparse
import pathlib
import re
import sys

# Data-root .txt files read once per start (no live re-read, so no alias yet; fix 273f may add them).
ALLOWED_TXT = {
    'focus-gate.txt',           # fix 190, when the pad is made
    'utility-cache-drive.txt',  # fixes 150c-211, at emulator setup
    # Fix 277's own measure-only switch, re-read by its own code; its patch applies after 273's,
    # so a diag alias for it would have to come with 277 itself (or a later fix).
    'memexport-touch.txt',
}

TITLE_DIRS = ['src', 'platform', 'port', 'include', 'reconstructed']
CORE_DIR = '.deps/xenia-canary/src'


def sources(tree):
    for d in TITLE_DIRS + [CORE_DIR]:
        base = tree / d
        if not base.is_dir():
            continue
        for path in base.rglob('*'):
            if path.suffix in ('.cc', '.cpp', '.h', '.hpp', '.inc') and path.is_file():
                yield path


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--tree', required=True)
    tree = pathlib.Path(parser.parse_args().tree)
    header = tree / 'include/xbox360ps5/diag_switch.hpp'
    if not header.is_file():
        listed = '273-runtime-diag' in (tree / 'SOURCES.json').read_text(encoding='utf-8', errors='replace') \
            if (tree / 'SOURCES.json').is_file() else False
        if listed:
            print('FAIL: SOURCES.json lists fix 273, but include/xbox360ps5/diag_switch.hpp is missing')
            return 1
        print('check-diag-sites: skipped (fix 273 left out)')
        return 0
    failures = []
    head = header.read_text(encoding='utf-8')
    aliases = re.findall(r'\{"([a-z0-9-]+)", "([a-z0-9.-]+\.txt)", (?:nullptr|"[^"]*"), "[^"]*"\}', head)
    if len(aliases) < 12:
        failures.append(f'(a) kAliases parsed {len(aliases)} entries, expected at least 12')
    enum = re.search(r'enum class Id : uint16_t \{(.*?)\};', head, re.S)
    ids = set(re.findall(r'\b(k[A-Z][A-Za-z0-9]*)\b', enum.group(1))) - {'kCount'} if enum else set()
    if not ids:
        failures.append('(c) no Id enum found in diag_switch.hpp')

    texts = {}
    for path in sources(tree):
        try:
            texts[path] = path.read_text(encoding='utf-8', errors='replace')
        except OSError:
            continue

    # (a) alias sites
    alias_files = {f for _, f in aliases}
    for name, file in aliases:
        literal = f'XBOX360PS5_DATA_ROOT "/{file}"'
        call = f'AliasText("{name}"'
        found = False
        for path, text in texts.items():
            if path == header:
                continue
            at = text.find(call)
            if at < 0:
                continue
            lines_after = text[at:].split('\n')[:40]
            if any(literal in l for l in lines_after):
                found = True
                break
        if not found:
            failures.append(f'(a) {name}: no AliasText("{name}" within 40 lines before {literal}')
    # (b) every data-root .txt literal is an alias or allowed
    for path, text in texts.items():
        for m in re.finditer(r'XBOX360PS5_DATA_ROOT "/([A-Za-z0-9_.-]+\.txt)"', text):
            name = m.group(1)
            if name not in alias_files and name not in ALLOWED_TXT:
                line = text.count('\n', 0, m.start()) + 1
                failures.append(f'(b) {path.relative_to(tree)}:{line}: {name} is read from the data root '
                                'but is neither a diag alias nor on check-diag-sites.py\'s allow-list')
    # (c) hooks name real ids
    hook = re.compile(r'diag::(?:Enabled|OneIn|Snapped|Line|Due|SetReporter|SetSnapper|Words)\(\s*'
                      r'(?:xbox360ps5::)?(?:diag::)?Id::(k[A-Za-z0-9]+)')
    for path, text in texts.items():
        for m in hook.finditer(text):
            if m.group(1) not in ids:
                line = text.count('\n', 0, m.start()) + 1
                failures.append(f'(c) {path.relative_to(tree)}:{line}: Id::{m.group(1)} is not in diag::Id')
        for line_no, line in enumerate(text.splitlines(), 1):
            if re.search(r'gpu_diag::enabled\s*=[^=]', line) and 'diag::Enabled' in line:
                failures.append(f'(d) {path.relative_to(tree)}:{line_no}: gpu_diag::enabled set from a diag probe')
    # (d) lifecycle
    main_cpp = tree / 'src/canary_game_main.cpp'
    if main_cpp in texts:
        m = texts[main_cpp]
        for call in ('xbox360ps5::diag::SetSink(', 'xbox360ps5::diag::Load(XBOX360PS5_DATA_ROOT, settings_title)',
                     'xbox360ps5::diag::Start()'):
            if call not in m:
                failures.append(f'(d) canary_game_main.cpp: {call} missing')
        lines = m.split('\n')
        for i, l in enumerate(lines):
            if re.search(r'^\s*xe::ShutdownLogging\(\);', l):
                window = '\n'.join(lines[max(0, i - 25):i])
                if 'xbox360ps5::diag::Stop();' not in window:
                    failures.append(f'(d) canary_game_main.cpp:{i + 1}: ShutdownLogging without diag::Stop() before it')
        # Fix 273d: every LoadExec leaves through LoadExecLogged (fix 276's exit_hook too); the
        # diagnostics stop there, before the process is replaced.
        if (tree / 'include/xbox360ps5/gpu_time.hpp').is_file():
            at = m.find('int LoadExecLogged(')
            body = m[at:m.find('\n}', at)] if at >= 0 else ''
            stop = body.find('xbox360ps5::diag::Stop();')
            call = body.find('return (sceSystemServiceLoadExec)(path, argv);')
            if stop < 0 or call < 0 or stop > call:
                failures.append('(d) canary_game_main.cpp: LoadExecLogged must call diag::Stop() before the LoadExec')
            if '#define sceSystemServiceLoadExec(path, argv) LoadExecLogged(path, argv, __LINE__)' not in m:
                failures.append('(d) canary_game_main.cpp: sceSystemServiceLoadExec no longer goes through LoadExecLogged')
        if m.find('xbox360ps5::diag::Load(') > m.find('emulator.Setup(') >= 0:
            failures.append('(d) canary_game_main.cpp: diag::Load must come before emulator.Setup')
    else:
        failures.append('(d) src/canary_game_main.cpp missing')
    ts = tree / 'src/title_switch.cpp'
    t = texts.get(ts, '')
    at = t.find('void LoadGameConfigs(')
    if at < 0 or 'xbox360ps5::diag::SetTitle(title_id);' not in t[at:at + 600]:
        failures.append('(d) title_switch.cpp: LoadGameConfigs does not call diag::SetTitle(title_id)')

    # (e) the test-only marker only under its compile-time option
    for path, text in texts.items():
        for m in re.finditer(r'xbox360ps5-diag-test-only', text):
            opened = []
            for line in text[:m.start()].split('\n'):
                s = line.strip()
                if s.startswith('#if'):
                    opened.append(s)
                elif s.startswith('#endif') and opened:
                    opened.pop()
            if not any('XBOX360PS5_DIAG_HEAP_NEW' in o for o in opened):
                line = text.count('\n', 0, m.start()) + 1
                failures.append(f'(e) {path.relative_to(tree)}:{line}: the test-only marker outside '
                                '#if defined(XBOX360PS5_DIAG_HEAP_NEW)')

    for f in failures:
        print('FAIL:', f)
    if failures:
        print(f'check-diag-sites: {len(failures)} failures')
        return 1
    print(f'check-diag-sites: all checks passed ({len(aliases)} aliases, {len(ids)} probe ids)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
