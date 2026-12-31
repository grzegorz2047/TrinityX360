"""Host check of the core on the base of UCL's (tools/source-1.0.2/ucl_core.py, docs/UCL-CORE.md).

    python3 -I tools/check-ucl-core.py

On small repositories made here (no network, no Xenia), with a stand-in for UCL's build.py:
- a change only one side made is in the merged core, a file only the port has keeps its CRLF lines,
  and a line both sides changed is a conflict that build() leaves in the tree when asked to;
- save() writes the resolution, and build() on a fresh core then gives the resolved tree byte for
  byte, with HEAD at the public commit and SOURCES.json's record filled in;
- a fix that touches a resolved line stops the build instead of merging it wrongly, and so does a
  resolution that leaves a marker behind.
And of what is committed: the pin is a full commit of the UCL repository; the resolution adds no
conflict marker and names no path outside the core; the title patch keeps to the title's folders;
assemble.py builds the shipped core unless asked, and never a release with the other.
"""
import contextlib
import io
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
TOOLS = REPO / 'tools/source-1.0.2'
sys.dont_write_bytecode = True
sys.path.insert(0, str(TOOLS))
import assemble  # noqa: E402
import ucl_core  # noqa: E402

RECIPE = '''
import subprocess
def pins():
    return {{'XENIA_URL': {core!r}, 'XENIA_REV': {rev!r}, 'NETPLAY_URL': 'netplay', 'NETPLAY_REV': 'n'}}
def fetch(tree, url, rev):
    subprocess.run(['git', 'fetch', '-q', url, rev], cwd=tree, check=True)
def netplay(tree, pin):
    subprocess.run(['git', 'read-tree', pin['XENIA_REV']], cwd=tree, check=True)
    return pin['XENIA_REV']
'''
LINES = [f'line {n}' for n in range(40)]


def git(tree, *args):
    return subprocess.run(['git', '-C', str(tree), '-c', 'user.name=check', '-c', 'user.email=check',
                           '-c', 'commit.gpgSign=false', '-c', 'core.autocrlf=false', *args],
                          check=True, capture_output=True, text=True).stdout.strip()


def commit(tree, files):
    for name, text in files.items():
        (tree / name).parent.mkdir(parents=True, exist_ok=True)
        (tree / name).write_bytes(text if isinstance(text, bytes) else text.encode())
    git(tree, 'add', '-A')
    git(tree, 'commit', '-q', '-m', 'files')
    return git(tree, 'rev-parse', 'HEAD')


def edited(changes):
    return '\n'.join(changes.get(n, line) for n, line in enumerate(LINES)) + '\n'


class World:
    """An upstream with two commits, a UCL repository that pins the second, and assembled trees."""

    def __init__(self, work):
        self.work = work
        self.upstream = work / 'upstream'
        self.upstream.mkdir()
        git(self.upstream, 'init', '-q')
        git(self.upstream, 'config', 'uploadpack.allowAnySHA1InWant', 'true')
        self.base = commit(self.upstream, {
            '.gitattributes': '* text=auto\n', '.gitignore': 'build/\n',
            '.gitmodules': '[submodule "third_party/SDL3"]\n\tpath = third_party/SDL3\n\turl = none\n',
            'third_party/readme': 'x\n', 'src/a.cc': edited({}), 'src/b.cc': edited({})})
        self.rev = commit(self.upstream, {
            'src/a.cc': edited({3: 'line 3 upstream', 20: 'line 20 upstream'}), 'src/new.cc': 'new\n'})
        ucl = work / 'ucl'
        ucl.mkdir()
        git(ucl, 'init', '-q')
        git(ucl, 'config', 'uploadpack.allowAnySHA1InWant', 'true')
        pin = commit(ucl, {'cores/x360/build.py': RECIPE.format(core=str(self.upstream), rev=self.rev)})
        self.data = work / 'data'
        self.data.mkdir()
        (self.data / 'pins.env').write_text(f'# a comment\nUCL_URL={ucl}\nUCL_REV={pin}\n')
        ucl_core.DATA = self.data
        ucl_core.RESOLUTION = self.data / 'resolution.patch'
        ucl_core.TITLE = self.data / 'title.patch'

    def tree(self, name, changes=None):
        """An assembled tree: the base commit checked out, the port as uncommitted work on it."""
        out = self.work / name
        core = out / ucl_core.CORE
        core.parent.mkdir(parents=True)
        subprocess.run(['git', 'clone', '-q', str(self.upstream), str(core)], check=True)
        git(core, 'checkout', '-q', '--detach', self.base)
        port = {20: 'line 20 port', 35: 'line 35 port', **(changes or {})}
        (core / 'src/a.cc').write_text(edited(port))
        (core / 'src/b.cc').write_text(edited({1: 'line 1 port'}))
        (core / 'src/port.h').write_bytes(b'one\r\ntwo\r\n')
        for folder in ucl_core.TITLE_FOLDERS:
            (out / folder).mkdir()
        (out / 'src/title.cpp').write_bytes(b'old call\r\n')
        return out, core

    def build(self, out, core, **kwargs):
        report = {'core': {'base': f'https://example.com/netplay.git {self.base}'}}
        with contextlib.redirect_stdout(io.StringIO()):
            ucl_core.build(out, core, self.base, self.work / 'cache', set(), report, **kwargs)
        return report


def refused(function, *args, **kwargs):
    """The reason a call stops the program with, or None when it does not."""
    try:
        with contextlib.redirect_stderr(io.StringIO()):
            function(*args, **kwargs)
    except SystemExit as stop:
        return str(stop.code)
    return None


def files(core):
    return {str(p.relative_to(core)): p.read_bytes() for p in core.rglob('*')
            if p.is_file() and '.git' not in p.relative_to(core).parts}


def check_merge(world):
    old, _ = world.tree('old')
    out, core = world.tree('first')
    report = world.build(out, core, resolve=False)
    text = (core / 'src/a.cc').read_text()
    assert '<<<<<<< ucl\nline 20 upstream\n=======\nline 20 port\n>>>>>>> ps5\n' in text, text
    assert 'line 3 upstream' in text and 'line 35 port' in text
    assert (core / 'src/b.cc').read_text() == edited({1: 'line 1 port'})
    assert (core / 'src/new.cc').exists() and (core / 'src/port.h').read_bytes() == b'one\r\ntwo\r\n'
    assert report['core']['conflicts'] == ['src/a.cc']
    assert 'still unresolved: ' in refused(ucl_core.save, out, old)

    resolved = edited({3: 'line 3 upstream', 20: 'line 20 both', 35: 'line 35 port'})
    (core / 'src/a.cc').write_text(resolved)
    (out / 'src/title.cpp').write_bytes(b'new call\r\n')
    with contextlib.redirect_stdout(io.StringIO()):
        ucl_core.save(out, old)
    again, fresh = world.tree('second')
    report = world.build(again, fresh)
    assert files(fresh) == files(core) and (fresh / 'src/a.cc').read_text() == resolved
    assert (again / 'src/title.cpp').read_bytes() == b'new call\r\n'
    assert git(fresh, 'rev-parse', 'HEAD') == world.rev
    record = report['core']
    assert record['name'] == 'ucl' and record['base'] == f'{world.upstream} {world.rev}'
    assert record['ps5_port_base'].endswith(world.base) and record['submodules_excluded'] == ['third_party/SDL3']
    json.dumps(report)
    print('  the merge: both sides kept, a conflict resolved once and applied to a fresh core')


def check_stops(world):
    # A later fix beside the resolution merges by itself; one on a line it resolves does not.
    out, core = world.tree('beside', {10: 'line 10 fix'})
    world.build(out, core)
    assert 'line 10 fix' in (core / 'src/a.cc').read_text() and 'line 20 both' in (core / 'src/a.cc').read_text()
    # The real git says on stderr which hunk failed; the reason is what is looked at.
    quiet = os.dup(2)
    with open(os.devnull, 'w') as null:
        os.dup2(null.fileno(), 2)
        try:
            reason = refused(world.build, *world.tree('touched', {20: 'line 20 fix'}))
        finally:
            os.dup2(quiet, 2)
            os.close(quiet)
    assert reason and 'no longer fits the merge' in reason, reason
    ucl_core.RESOLUTION.write_text(
        'diff --git a/src/b.cc b/src/b.cc\n--- a/src/b.cc\n+++ b/src/b.cc\n@@ -1,2 +1,2 @@\n'
        '-line 0\n+line zero\n line 1 port\n')
    reason = refused(world.build, *world.tree('left'))
    assert reason and 'does not resolve' in reason and 'src/a.cc' in reason, reason
    print('  a fix on a resolved line and a marker left behind stop the build')


def check_no_maintenance(work):
    """git's background maintenance is off in a repository, the user's own settings stay."""
    mine = work / 'mine.gitconfig'
    mine.write_text('[user]\n\tname = somebody\n[gc]\n\tauto = 5\n')
    environment = dict(os.environ, GIT_CONFIG_GLOBAL=str(mine))
    for _ in range(2):  # a second call does not make the file include itself
        ucl_core.no_maintenance(work / 'settings', environment)
        got = {key: subprocess.run(['git', 'config', key], cwd=work, env=environment, check=True,
                                   capture_output=True, text=True).stdout.strip()
               for key in ('user.name', 'gc.auto', 'maintenance.auto')}
        assert got == {'user.name': 'somebody', 'gc.auto': '0', 'maintenance.auto': 'false'}, got
    print('  no git maintenance in the background while the tree is made')


def check_committed():
    data = TOOLS / 'ucl-core'
    pin = ucl_core.read_pins((data / 'pins.env').read_text(encoding='utf-8'))
    assert set(pin) == {'UCL_URL', 'UCL_REV'} and pin['UCL_URL'] == 'https://github.com/grzegorz2047/ucl.git'
    assert re.fullmatch(r'[0-9a-f]{40}', pin['UCL_REV'])
    resolution = (data / 'resolution.patch').read_bytes()
    assert not re.search(rb'^\+(<<<<<<< ucl|=======|>>>>>>> ps5)\r?$', resolution, re.M), 'a marker is added'
    named = re.findall(rb'^diff --git a/(\S+) b/(\S+)$', resolution, re.M)
    assert named and all(a == b and b'..' not in a for a, b in named)
    title = (data / 'title.patch').read_bytes()
    named = re.findall(rb'^diff --git a/(\S+) b/(\S+)$', title, re.M)
    assert named and all(a.split(b'/')[0].decode() in ucl_core.TITLE_FOLDERS for a, _ in named)
    assert b'\r\n' in title, 'title.patch lost the CRLF lines of the files it changes (.gitattributes)'
    print('  the committed pin and patches')


def check_choice():
    assert assemble.resolve_core(None, None) == 'netplay' == assemble.resolve_core(' ', '')
    assert assemble.resolve_core(None, 'ucl') == 'ucl' == assemble.resolve_core('ucl', 'netplay')
    assert assemble.resolve_core('netplay', None, release=True) == 'netplay'
    assert 'test builds only' in refused(assemble.resolve_core, None, 'ucl', release=True)
    assert 'one of' in refused(assemble.resolve_core, 'canary', None)
    workflow = (REPO / '.github/workflows/build-source-1.0.2.yml').read_text(encoding='utf-8')
    assert workflow.count('PS5X360_CORE: ${{ inputs.core }}') == 2  # its checks and its compile
    release = (REPO / '.github/workflows/release-source.yml').read_text(encoding='utf-8')
    assert 'PS5X360_CORE' not in release and not re.search(r'^\s+core:', release, re.M)
    print('  the shipped core by default, and in every release')


def main():
    check_committed()
    check_choice()
    with tempfile.TemporaryDirectory(prefix='check-ucl-core-') as temp:
        check_no_maintenance(Path(temp).resolve())
        world = World(Path(temp).resolve())
        check_merge(world)
        check_stops(world)
    print('check-ucl-core: ok')


if __name__ == '__main__':
    main()
