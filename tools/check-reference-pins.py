"""Host check of the mihawk-99 reference pins (PS5_Vulkan, PS5_Mesa, PS5_PayloadSDK).

    python3 -I tools/check-reference-pins.py

On 2026-10-05 mihawk-99 rewrote the history of PS5_Mesa and PS5_PayloadSDK (same trees, new
commit ids), and the old ids are no longer on any branch. PS5_Vulkan fde9e379 is the first commit
whose RADV recipe names the new ids itself (Mesa 7b59ef27c1b, SDK b83202be73e9), so the build
fetches exactly what the recipe names and rewrites nothing. This checks:

- build-source-1.0.2.yml (env PS5_*_REV), build-ps5.yml (fetch_pinned) and
  tools/build-radv-platform.sh name the same three commits, and none of them names a retired or
  superseded id (the pre-rewrite ids, PS5_Vulkan 3f3ee69 and Mesa 504adad of the re-pin);
- build-radv-platform.sh checks the PS5_Vulkan, Mesa and SDK commits by their tree ids, then that
  the fetched recipe names the same Mesa and SDK commits, before it runs the recipe's
  setup-native-dependencies.sh and build-radv.sh;
- that recipe check (recipe_pin, taken from build-radv-platform.sh and run with bash on fake
  PS5_Vulkan checkouts): PS5_Vulkan fde9e379's two lines pass; 3f3ee69's old ids, PS5_Vulkan
  main's environment override, a second assignment, an indented one, another id and a missing
  file each fail with a message. The bash part is skipped with a notice when no bash is found
  (CI has it);
- the RADV cache key of build-source-1.0.2.yml changes with each of the three pins and with
  build-radv-platform.sh, and tools/repin-radv-recipe.sh (the rewrite the previous pin needed)
  is gone and named nowhere.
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
NAMERS = (REPO / '.github/workflows/source-fix-checks.yml', REPO / '.github/workflows/release-source.yml',
          REPO / 'tools/source-1.0.2/run-fix-checks.sh', SOURCE_WF, PS5_WF, PLATFORM)

VULKAN = 'fde9e3798c2ec1d8fccc90d5067cd6060490607f'
VULKAN_TREE = 'd93ef18209196da8e8bc203882be96d95f79d956'
MESA = '7b59ef27c1b09b9671bc4153c41940c3155c3af2'
MESA_TREE = '35f9144adb13cc7e06ef0eb60f50d69d03225e98'
SDK = 'b83202be73e930050e00de0f1b4d9ec46c0391bf'
SDK_TREE = '4030745bd5a0ffabc3e16f6dbeb98e8c8d8bd5fa'
# Before the rewrite (Mesa, SDK), and the pins of the re-pin that PS5_Vulkan fde9e379 replaced.
RETIRED = ('0b2d6d1a61d9bbf89cf8beb88a696144f67c61f8', '95c08f27386fc698f6bbe21dde3030140a41d10b',
           '3f3ee69607013b345d2baa6d6a37c86745649a08', '504adad77f969258b6deffd4ae85902fb66135aa')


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
    assert one(r'^reference_tree=([0-9a-f]{40})$', platform, 'vulkan tree') == VULKAN_TREE
    assert one(r'^mesa_revision=([0-9a-f]{40})$', platform, 'mesa') == MESA
    assert one(r'^mesa_tree=([0-9a-f]{40})$', platform, 'mesa tree') == MESA_TREE
    assert one(r'^sdk_revision=([0-9a-f]{40})$', platform, 'sdk') == SDK
    assert one(r'^sdk_tree=([0-9a-f]{40})$', platform, 'sdk tree') == SDK_TREE
    for path, text in ((SOURCE_WF, source), (PS5_WF, ps5), (PLATFORM, platform)):
        for old in RETIRED:
            assert old not in text, f'{path.name} still names the retired id {old}'
    # The tree checks and the recipe's pins come before the recipe runs.
    lines = platform.splitlines()

    def at(needle):
        hits = [i for i, line in enumerate(lines) if needle in line]
        assert len(hits) == 1, (needle, hits)
        return hits[0]
    vulkan_check = at('rev-parse HEAD) == "$expected_reference"')
    vulkan_tree = at('"HEAD^{tree}") == "$reference_tree"')
    mesa_check = at('"$mesa_revision^{tree}") == "$mesa_tree"')
    sdk_check = at('"$sdk_revision^{tree}") == "$sdk_tree"')
    mesa_pin = at('recipe_pin tools/build-radv.sh mesa_revision "$mesa_revision"')
    sdk_pin = at('recipe_pin tools/setup-native-dependencies.sh sdk_revision "$sdk_revision"')
    setup = at('bash "$reference/tools/setup-native-dependencies.sh"')
    build = at('bash "$reference/tools/build-radv.sh" release')
    assert max(vulkan_check, vulkan_tree, mesa_check, sdk_check) < min(mesa_pin, sdk_pin), lines
    assert max(mesa_pin, sdk_pin) < setup < build, (mesa_pin, sdk_pin, setup, build)
    print('  pins: workflows and build-radv-platform.sh agree, no retired id, tree and recipe checks first')
    return platform


def check_cache_key_and_repin():
    source = read(SOURCE_WF)
    key = one(r'^\s*key: (radv-native-.*)$', source, 'radv cache key')
    for part in ('${{ env.PS5_VULKAN_REV }}', '${{ env.PS5_MESA_REV }}', '${{ env.PS5_PAYLOAD_SDK_REV }}'):
        assert part in key, (part, key)
    hashed = re.findall(r"hashFiles\(([^)]*)\)", key)
    assert hashed == ["'tools/build-radv-platform.sh'"], hashed
    assert not REPIN.exists(), f'{REPIN.name} is back; the recipe at {VULKAN[:12]} needs no rewrite'
    for path in NAMERS:
        assert 'repin-radv-recipe' not in read(path), f'{path.name} still names repin-radv-recipe.sh'
    print('  cache key: the three pins and build-radv-platform.sh; repin-radv-recipe.sh gone')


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


# The two files as PS5_Vulkan fde9e379 has them, cut down to the lines around the pins.
RADV_SH = ('#!/usr/bin/env bash\n'
           '# PS5 Vulkan - build RADV from my Mesa fork at its pinned revision.\n'
           'mesa_fork="${PS5_MESA_FORK:-$root/../PS5_Mesa}"\n'
           f'mesa_revision={MESA}\n'
           'variant=${1:-debug}\n'
           'git -C "$mesa_fork" cat-file -e "$mesa_revision^{commit}" 2>/dev/null ||\n'
           f'# mesa_revision={RETIRED[0]} in a comment does not count\n'
           '    -Dradv-build-id="$mesa_revision"\n')
SETUP_SH = ('#!/usr/bin/env bash\n'
            'sdk_fork="${PS5_PAYLOAD_SDK_FORK:-$root/../PS5_PayloadSDK}"\n'
            f'sdk_revision={SDK}\n'
            'zlib_hash="bb329a0a2cd0274d05519d61c667c062e06990d72e125ee2dfa8de64f0119d16"\n')


def recipe_function(platform):
    match = re.search(r'^recipe_pin\(\) \{\n.*?^\}\n', platform, re.M | re.S)
    assert match, 'build-radv-platform.sh: no recipe_pin function'
    return match.group(0)


def check_recipe_pin(platform, scratch):
    bash = find_bash()
    if not bash:
        print('  notice: no bash found, recipe_pin not run (CI runs it)')
        return
    function = recipe_function(platform)

    def run(name, radv=RADV_SH, setup=SETUP_SH):
        root = scratch / name
        (root / 'tools').mkdir(parents=True)
        if radv is not None:
            (root / 'tools/build-radv.sh').write_bytes(radv.encode())
        if setup is not None:
            (root / 'tools/setup-native-dependencies.sh').write_bytes(setup.encode())
        script = ('set -euo pipefail\n' + function +
                  f'reference={root.as_posix()}\n'
                  f'recipe_pin tools/build-radv.sh mesa_revision {MESA}\n'
                  f'recipe_pin tools/setup-native-dependencies.sh sdk_revision {SDK}\n'
                  'echo recipe-ok\n')
        return subprocess.run([bash, '-c', script], capture_output=True, text=True, timeout=60)

    ok = run('ok')
    assert ok.returncode == 0 and ok.stdout.strip() == 'recipe-ok', ok

    def refused(name, needle, **files):
        result = run(name, **files)
        assert result.returncode != 0 and 'recipe-ok' not in result.stdout, (name, result)
        assert needle in result.stderr, (name, result.stderr)
    mesa_line = f'mesa_revision={MESA}\n'
    # PS5_Vulkan 3f3ee69: the ids from before the rewrite.
    refused('old-mesa', f"it says: mesa_revision={RETIRED[0]}",
            radv=RADV_SH.replace(mesa_line, f'mesa_revision={RETIRED[0]}\n', 1))
    refused('old-sdk', f"it says: sdk_revision={RETIRED[1]}", setup=SETUP_SH.replace(SDK, RETIRED[1]))
    # PS5_Vulkan f410e67 to main: the environment chooses, with another default.
    refused('override', 'PS5_MESA_REVISION', radv=RADV_SH.replace(
        mesa_line, 'mesa_revision=${PS5_MESA_REVISION:-1ba9874f478657ccf6da72ce55f0260164cc0bd0}\n', 1))
    refused('other', 'mesa_revision=47e9eb61ee7e', radv=RADV_SH.replace(
        mesa_line, 'mesa_revision=47e9eb61ee7e1112194557e1e047178562827bc6\n', 1))
    refused('twice', 'once', radv=RADV_SH + mesa_line)
    refused('indented', 'once', radv=RADV_SH + '    ' + mesa_line)
    refused('blank-setup', 'it says: nothing', setup='')
    refused('no-recipe', 'tools/build-radv.sh: missing', radv=None)
    print('  recipe_pin: fde9e379 passes; old ids, an override, another id, a second line or no file fail')


def main():
    platform = check_pins()
    check_cache_key_and_repin()
    with tempfile.TemporaryDirectory() as scratch:
        check_recipe_pin(platform, Path(scratch))
    print('PASS: PS5_Vulkan fde9e379 and the PS5_Mesa and PS5_PayloadSDK commits its recipe names')


if __name__ == '__main__':
    main()
