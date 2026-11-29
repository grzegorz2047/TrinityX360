"""Host check of the mihawk-99 reference pins (PS5_Vulkan, PS5_Mesa, PS5_PayloadSDK).

    python3 -I tools/check-reference-pins.py

On 2026-10-05 mihawk-99 rewrote the history of PS5_Mesa and PS5_PayloadSDK (same trees, new
commit ids), and the old ids we pinned are no longer on any branch. This checks:

- build-source-1.0.2.yml (env PS5_*_REV), build-ps5.yml (fetch_pinned) and
  tools/build-radv-platform.sh name the same three commits, and none of them names a retired id;
- build-radv-platform.sh checks the Mesa and SDK commits by their tree ids and runs
  tools/repin-radv-recipe.sh before the recipe's setup-native-dependencies.sh and build-radv.sh;
- tools/repin-radv-recipe.sh, run with bash on a fake PS5_Vulkan checkout: it rewrites only the
  two pin lines of PS5_Vulkan 3f3ee69 (every other byte stays), a second run changes nothing, and
  a recipe whose pin line is something else (as on PS5_Vulkan main), a duplicated line or a bad id
  makes it fail without touching the files. The bash part is skipped with a notice when no bash
  is found (CI has it).
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
SOURCE_WF = REPO / '.github/workflows/build-source-1.0.2.yml'
PS5_WF = REPO / '.github/workflows/build-ps5.yml'
PLATFORM = REPO / 'tools/build-radv-platform.sh'
REPIN = REPO / 'tools/repin-radv-recipe.sh'

VULKAN = '3f3ee69607013b345d2baa6d6a37c86745649a08'
MESA = '504adad77f969258b6deffd4ae85902fb66135aa'
MESA_TREE = 'b401dd617673a9846b77e8b91ab21670ca686869'
SDK = 'b83202be73e930050e00de0f1b4d9ec46c0391bf'
SDK_TREE = '4030745bd5a0ffabc3e16f6dbeb98e8c8d8bd5fa'
OLD_MESA = '0b2d6d1a61d9bbf89cf8beb88a696144f67c61f8'
OLD_SDK = '95c08f27386fc698f6bbe21dde3030140a41d10b'


def read(path):
    data = path.read_bytes()
    assert b'\r' not in data, f'{path.name}: CR in file'
    return data.decode('utf-8')


def one(pattern, text, what):
    found = re.findall(pattern, text, re.M)
    assert len(found) == 1, (what, found)
    return found[0]


def check_pins():
    source = read(SOURCE_WF)
    pins = {key: one(rf'^  {key}: ([0-9a-f]{{40}})$', source, key)
            for key in ('PS5_VULKAN_REV', 'PS5_MESA_REV', 'PS5_PAYLOAD_SDK_REV')}
    assert pins == {'PS5_VULKAN_REV': VULKAN, 'PS5_MESA_REV': MESA, 'PS5_PAYLOAD_SDK_REV': SDK}, pins
    ps5 = read(PS5_WF)
    for repo, rev in (('PS5_Vulkan', VULKAN), ('PS5_Mesa', MESA), ('PS5_PayloadSDK', SDK)):
        assert one(rf'^\s*fetch_pinned {repo} ([0-9a-f]{{40}})$', ps5, repo) == rev, repo
    platform = read(PLATFORM)
    assert one(r'^expected_reference=([0-9a-f]{40})$', platform, 'vulkan') == VULKAN
    assert one(r'^mesa_revision=([0-9a-f]{40})$', platform, 'mesa') == MESA
    assert one(r'^mesa_tree=([0-9a-f]{40})$', platform, 'mesa tree') == MESA_TREE
    assert one(r'^sdk_revision=([0-9a-f]{40})$', platform, 'sdk') == SDK
    assert one(r'^sdk_tree=([0-9a-f]{40})$', platform, 'sdk tree') == SDK_TREE
    for path, text in ((SOURCE_WF, source), (PS5_WF, ps5), (PLATFORM, platform)):
        for old in (OLD_MESA, OLD_SDK):
            assert old not in text, f'{path.name} still names the retired id {old}'
    # The tree checks and the re-pin come before the recipe runs.
    lines = platform.splitlines()

    def at(needle):
        hits = [i for i, line in enumerate(lines) if needle in line]
        assert len(hits) == 1, (needle, hits)
        return hits[0]
    mesa_check = at('"$mesa_revision^{tree}") == "$mesa_tree"')
    sdk_check = at('"$sdk_revision^{tree}") == "$sdk_tree"')
    repin = at('bash "$root/tools/repin-radv-recipe.sh" "$reference" "$mesa_revision" "$sdk_revision"')
    setup = at('bash "$reference/tools/setup-native-dependencies.sh"')
    build = at('bash "$reference/tools/build-radv.sh" release')
    assert mesa_check < repin and sdk_check < repin < setup < build, (mesa_check, sdk_check, repin, setup, build)
    repin_text = read(REPIN)
    assert f'old_mesa={OLD_MESA}\n' in repin_text and f'old_sdk={OLD_SDK}\n' in repin_text
    print('  pins: workflows and build-radv-platform.sh agree, no retired id, tree checks and re-pin first')


def find_bash():
    configured = os.environ.get('PS5X360_BASH')
    if configured:
        return configured
    if os.name == 'nt':
        git = shutil.which('git')
        if git:  # Git for Windows: <Git>/cmd/git.exe or <Git>/mingw64/bin/git.exe
            for base in list(Path(git).resolve().parents)[:3]:
                for candidate in (base / 'bin/bash.exe', base / 'usr/bin/bash.exe'):
                    if candidate.is_file():
                        return str(candidate)
        return None
    return shutil.which('bash')


# The two files as PS5_Vulkan 3f3ee69 has them, cut down to the lines around the pins.
RADV_SH = ('#!/usr/bin/env bash\n'
           '# PS5 Vulkan - build RADV from my Mesa fork at its pinned revision.\n'
           'mesa_fork="${PS5_MESA_FORK:-$root/../PS5_Mesa}"\n'
           f'mesa_revision={OLD_MESA}\n'
           'git -C "$mesa_fork" cat-file -e "$mesa_revision^{commit}" 2>/dev/null ||\n'
           f'# mesa_revision={OLD_MESA} in a comment stays\n')
SETUP_SH = ('#!/usr/bin/env bash\n'
            'sdk_fork="${PS5_PAYLOAD_SDK_FORK:-$root/../PS5_PayloadSDK}"\n'
            f'sdk_revision={OLD_SDK}\n'
            'zlib_hash="bb329a0a2cd0274d05519d61c667c062e06990d72e125ee2dfa8de64f0119d16"\n')


def make_reference(root, radv=RADV_SH, setup=SETUP_SH):
    tools = root / 'tools'
    tools.mkdir(parents=True, exist_ok=True)
    (tools / 'build-radv.sh').write_bytes(radv.encode())
    (tools / 'setup-native-dependencies.sh').write_bytes(setup.encode())
    return root


def contents(root):
    return ((root / 'tools/build-radv.sh').read_bytes().decode(),
            (root / 'tools/setup-native-dependencies.sh').read_bytes().decode())


def run(bash, root, mesa=MESA, sdk=SDK):
    return subprocess.run([bash, str(REPIN), root.as_posix(), mesa, sdk],
                          capture_output=True, text=True, timeout=60)


def check_repin(scratch):
    bash = find_bash()
    if not bash:
        print('  notice: no bash found, repin-radv-recipe.sh not run (CI runs it)')
        return
    ref = make_reference(scratch / 'ok')
    result = run(bash, ref)
    assert result.returncode == 0, result
    radv, setup = contents(ref)
    assert radv == RADV_SH.replace(f'\nmesa_revision={OLD_MESA}\n', f'\nmesa_revision={MESA}\n'), radv
    assert setup == SETUP_SH.replace(f'sdk_revision={OLD_SDK}', f'sdk_revision={SDK}'), setup
    assert result.stdout.count('==> [repin]') == 2, result.stdout
    # A second run (a rerun of the CI step on the same checkout) changes nothing.
    again = run(bash, ref)
    assert again.returncode == 0 and '[repin]' not in again.stdout, again
    assert contents(ref) == (radv, setup)

    def refused(name, radv_text=RADV_SH, setup_text=SETUP_SH, mesa=MESA, sdk=SDK):
        bad = make_reference(scratch / name, radv_text, setup_text)
        before = contents(bad)
        result = run(bash, bad, mesa, sdk)
        assert result.returncode != 0, (name, result)
        assert contents(bad) == before, name
        return result.stderr
    # PS5_Vulkan main lets the environment choose: not this recipe, so no mapping.
    main_line = 'mesa_revision=${PS5_MESA_REVISION:-1ba9874f478657ccf6da72ce55f0260164cc0bd0}'
    assert 'expected exactly one line' in refused(
        'main', RADV_SH.replace(f'mesa_revision={OLD_MESA}\n', main_line + '\n', 1))
    assert 'found 2' in refused('twice', RADV_SH + f'mesa_revision={OLD_MESA}\n')
    assert 'found 0' in refused('other-sdk', setup_text=SETUP_SH.replace(OLD_SDK, '1' * 40))
    assert 'not a 40-hex' in refused('short', mesa=MESA[:12])
    assert 'not a 40-hex' in refused('upper', sdk=SDK.upper())
    assert 'found 0' in refused('blank-setup', setup_text='')
    empty = scratch / 'empty'
    (empty / 'tools').mkdir(parents=True)
    result = run(bash, empty)
    assert result.returncode != 0 and 'missing' in result.stderr, result
    print('  repin-radv-recipe.sh: only the two pin lines change, a rerun is a no-op, any other recipe fails')


def main():
    check_pins()
    with tempfile.TemporaryDirectory() as scratch:
        check_repin(Path(scratch))
    print('PASS: the reference pins name the current PS5_Mesa and PS5_PayloadSDK commits')


if __name__ == '__main__':
    main()
