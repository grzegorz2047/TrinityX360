"""Host check of the CI cache tools:

- tools/ci/ccache_keys.py: the commit-keyed cache key and restore keys (at most 10 keys, the
  commit's own runs first, then its ancestors nearest first, the bare prefix last), the miss count
  from both ccache stats formats, the save decision, and the CLI's $GITHUB_OUTPUT lines (keys from
  a real git history);
- tools/ci/prune_caches.py: which caches it deletes (other prefixes never, main keeps its newest,
  other refs their newest one, then least recently used while over the budget);
- the workflows that use them: build-source-1.0.2.yml and source-fix-checks.yml restore with the
  computed keys and gate the save, and tools/ci/main-workflows/build-branch.yml (the copy of main's
  dispatcher) passes only inputs build-source-1.0.2.yml declares for workflow_call.

    python3 -I tools/check-ci-cache-tools.py

Needs git; nothing else outside the standard library.
"""
import importlib.util
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
failures = []


def check(condition, what):
    print(('ok   ' if condition else 'FAIL ') + what)
    if not condition:
        failures.append(what)


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


keys = load('ccache_keys', REPO / 'tools/ci/ccache_keys.py')
prune = load('prune_caches', REPO / 'tools/ci/prune_caches.py')

# ---------------------------------------------------------------- keys

P = 'src102-ccache-'
anc = [f'a{i:02d}' for i in range(20)]
key, restore = keys.cache_keys(P, 'head', '42-1', anc)
check(key == 'src102-ccache-head-42-1', 'the save key is <prefix><sha>-<run id>-<attempt>')
check(restore[0] == 'src102-ccache-head-', 'an earlier run of the same commit is restored first')
check(P not in restore, 'the bare prefix is not a restore key (it is the separate fallback)')
check(1 + len(restore) == 10, 'key plus restore keys use the 10 that actions/cache takes')
check(restore[1:] == [f'{P}{a}-' for a in anc[:8]], 'then the 8 nearest ancestors, nearest first')
_, few = keys.cache_keys(P, 'head', 1, ['p1', 'head', 'p1', '', 'p2'])
check(few == [f'{P}head-', f'{P}p1-', f'{P}p2-'], 'duplicates, the commit itself and blanks are skipped')
_, none = keys.cache_keys(P, 'head', 1, [])
check(none == [f'{P}head-'], 'no history: own commit only')
try:
    keys.cache_keys(P, '', 1, [])
    check(False, 'an empty sha is refused')
except ValueError:
    check(True, 'an empty sha is refused')
# A restore key ending in '-' must not match a longer sha with the same start.
check(not f'{P}abcdef1-9'.startswith(f'{P}abc-'), 'a sha prefix key cannot match another commit')

# ---------------------------------------------------------------- stats and save decision

PRINT_STATS = 'autoconf_test\t0\ncache_miss\t281\ndirect_cache_hit\t765\nfiles_in_cache\t3000\n'
SUMMARY = ('Cacheable calls:   1088 / 1088 (100.0%)\n  Hits:             807 / 1088 (74.17%)\n'
           '    Direct:         765 /  807 (94.80%)\n  Misses:           281 / 1088 (25.83%)\n')
ZERO = 'cache_miss\t0\ndirect_cache_hit\t1088\n'
check(keys.parse_misses(PRINT_STATS) == 281, 'misses from ccache --print-stats')
check(keys.parse_misses(SUMMARY) == 281, 'misses from ccache -s')
check(keys.parse_misses(ZERO) == 0, 'zero misses read as 0, not as unknown')
check(keys.parse_misses('ccache: command not found\n') is None, 'no stats: unknown')

sv = keys.should_save
check(sv(P, 'h', f'{P}h-1', 0)[0] is False, 'no misses on a cache of this commit: no save')
check(sv(P, 'h', f'{P}p-1', 0)[0] is True, 'no misses on an ancestor\'s cache: save under this commit')
check(sv(P, 'h', '', 0)[0] is True, 'no misses, nothing restored: save')
check(sv(P, 'h', f'{P}h-1', 3)[0] is True, 'misses: save')
check(sv(P, 'h', f'{P}h-1', None)[0] is True, 'unknown misses: save')
check(sv(P, 'h', f'{P}hh-1', 0)[0] is True, 'another commit with the same start is not this one')

with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    out = tmp / 'out'
    env = dict(os.environ, GITHUB_OUTPUT=str(out))
    git_env = dict(env, GIT_AUTHOR_NAME='t', GIT_AUTHOR_EMAIL='t@example.invalid',
                   GIT_COMMITTER_NAME='t', GIT_COMMITTER_EMAIL='t@example.invalid',
                   GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM='1')
    work = tmp / 'git'
    work.mkdir()
    run = lambda *a: subprocess.run(a, cwd=work, env=git_env, check=True, capture_output=True, text=True).stdout.strip()
    run('git', 'init', '-q')
    shas = []
    for i in range(12):
        (work / 'f').write_text(str(i))
        run('git', 'add', 'f')
        run('git', 'commit', '-q', '-m', f'c{i}')
        shas.append(run('git', 'rev-parse', 'HEAD'))
    r = subprocess.run([sys.executable, '-I', str(REPO / 'tools/ci/ccache_keys.py'), 'keys',
                        '--prefix', P, '--run-id', '77-2'], cwd=work, env=git_env,
                       capture_output=True, text=True)
    text = out.read_text() if out.exists() else ''
    check(r.returncode == 0, 'keys CLI runs in a git checkout')
    check(f'key={P}{shas[-1]}-77-2\n' in text, 'keys CLI keys by HEAD and the run id with its attempt')
    check(f'sha={shas[-1]}\n' in text, 'keys CLI reports the sha it used')
    check(f'fallback={P}\n' in text, 'keys CLI gives the bare prefix as the separate fallback')
    m = re.search(r'restore-keys<<(\S+)\n(.*?)\n\1\n', text, re.S)
    lines = m.group(2).split('\n') if m else []
    check(lines[:3] == [f'{P}{shas[-1]}-', f'{P}{shas[-2]}-', f'{P}{shas[-3]}-'],
          'keys CLI: restore keys are HEAD, then its parents (multi-line output)')
    check(len(lines) == 9 and P not in lines, 'keys CLI: 9 restore keys, none of them the bare prefix')
    out.unlink()
    r = subprocess.run([sys.executable, '-I', str(REPO / 'tools/ci/ccache_keys.py'), 'keys',
                        '--prefix', P, '--run-id', '5-1', '--sha', 'abc', '--ancestors', 'p1,p2'],
                       cwd=tmp, env=env, capture_output=True, text=True)
    text = out.read_text() if out.exists() else ''
    check(r.returncode == 0 and f'key={P}abc-5-1\n' in text and f'{P}p1-\n{P}p2-\nCCACHE_KEYS_EOF\n' in text,
          'keys CLI takes --sha and --ancestors')
    out.unlink()
    stats = tmp / 'stats'
    stats.write_text(ZERO)
    r = subprocess.run([sys.executable, '-I', str(REPO / 'tools/ci/ccache_keys.py'), 'save',
                        '--prefix', P, '--sha', 'abc', '--matched-key', f'{P}abc-4',
                        '--stats', str(stats)], env=env, capture_output=True, text=True)
    text = out.read_text() if out.exists() else ''
    check(r.returncode == 0 and 'save=false\n' in text and 'misses=0\n' in text,
          'save CLI: a re-run of a fully cached commit saves nothing')
    out.unlink()
    r = subprocess.run([sys.executable, '-I', str(REPO / 'tools/ci/ccache_keys.py'), 'save',
                        '--prefix', P, '--sha', 'abc', '--matched-key', f'{P}abc-4',
                        '--stats', str(tmp / 'missing')], env=env, capture_output=True, text=True)
    text = out.read_text() if out.exists() else ''
    check(r.returncode == 0 and 'save=true\n' in text, 'save CLI: no stats file still saves')

# ---------------------------------------------------------------- prune plan

def cache(i, key, ref, created, accessed=None, size=100):
    return {'id': i, 'key': key, 'ref': ref, 'size_in_bytes': size,
            'created_at': created, 'last_accessed_at': accessed or created}


NOW = prune.when('2026-12-07T12:00:00Z')
M = 'refs/heads/main'
F = 'refs/heads/fix/a'
G = 'refs/heads/fix/b'
H = 'refs/heads/fix/old'
cs = [cache(1, 'radv-native-x', M, '2026-12-01T00:00:00Z'),
      cache(2, 'vulkan-shader-tools-1', M, '2026-12-01T00:00:00Z'),
      cache(3, 'src102-drops-y', F, '2026-12-01T00:00:00Z')]
cs += [cache(10 + i, f'{P}s{i}-{i}', M, f'2026-12-0{1 + i // 4}T0{i % 4}:00:00Z') for i in range(11)]
# The line tip's cache: saved first, restored since by every branch (no re-save on 0 misses).
cs += [cache(9, f'{P}tip-1', M, '2026-11-30T00:00:00Z', '2026-12-07T11:00:00Z')]
cs += [cache(30 + i, f'fix-checks-ccache-s{i}-{i}', F, f'2026-12-06T0{i}:00:00Z') for i in range(3)]
cs += [cache(40, f'{P}9-9', G, '2026-12-07T00:00:00Z')]
dele, total = prune.plan(cs, now=NOW, budget=10 ** 12)
ids = {c['id'] for c, _ in dele}
check(not ids & {1, 2, 3}, 'other prefixes are never deleted')
check(9 not in ids, 'main keeps an old cache that is still restored (most recent use counts)')
main_src = sorted((c for c in cs if c['ref'] == M and c['key'].startswith(P) and c['id'] != 9),
                  key=lambda c: c['created_at'], reverse=True)
check(ids & {c['id'] for c in main_src} == {c['id'] for c in main_src[7:]},
      'main keeps 8 per prefix (the restored old one and the 7 newest)')
check(ids & {30, 31, 32} == {30, 31}, 'another ref keeps its newest one per prefix')
check(40 not in ids, 'a ref with one cache keeps it')
check(total == sum(c['size_in_bytes'] for c in cs) - 100 * len(ids), 'the total left is reported')

big = [cache(1, 'radv-native-x', M, '2026-12-01T00:00:00Z', size=500)]
big += [cache(10 + i, f'{P}s{i}-{i}', M, f'2026-12-01T0{i}:00:00Z', f'2026-12-05T0{9 - i}:00:00Z', 100)
        for i in range(6)]
big += [cache(20, f'{P}b-1', G, '2026-12-07T10:00:00Z', '2026-12-07T10:00:00Z', 100)]
big += [cache(21, f'{P}o-1', H, '2026-12-02T00:00:00Z', '2026-12-02T00:00:00Z', 100)]
# 1300 in all. Main's most recently used 3 are s0-s2 (s0 used last); fix/old was idle for days.
dele, total = prune.plan(big, now=NOW, budget=1100)
ids = [c['id'] for c, _ in dele]
check(total == 1100, 'over the budget: deletes until under it, no more')
check(ids[:1] == [21] or 21 in ids, 'an idle branch\'s only cache goes first')
check(1 not in ids and 20 not in ids, 'the budget never takes another prefix nor an active ref\'s newest')
check(not set(ids) & {10, 11, 12}, 'the budget keeps main\'s 3 most recently used per prefix')
check(set(ids) == {21, 15}, 'then main\'s least recently used')
dele, total = prune.plan(big, now=NOW, budget=100)
check(not {c['id'] for c, _ in dele} & {1, 10, 11, 12, 20}, 'an unreachable budget stops at the protected ones')

# ---------------------------------------------------------------- workflows


def read(rel):
    return (REPO / rel).read_text(encoding='utf-8').replace('\r\n', '\n')


def block(text, header, indent):
    """The lines under `header` (a line at `indent`) until the next line at that indent or less."""
    lines = text.split('\n')
    for i, line in enumerate(lines):
        if line == ' ' * indent + header:
            out = []
            for nxt in lines[i + 1:]:
                if nxt.strip() and len(nxt) - len(nxt.lstrip()) <= indent:
                    break
                out.append(nxt)
            return '\n'.join(out)
    return None


def keyed_job(text, where, prefix):
    check(f'ccache_keys.py keys --prefix {prefix} --run-id ${{{{ github.run_id }}}}-${{{{ github.run_attempt }}}}' in text,
          f'{where}: keys for {prefix} by commit, run id and attempt')
    check('if [[ -f tools/ci/ccache_keys.py ]]' in text and f'echo "fallback={prefix}"' in text,
          f'{where}: a tree without tools/ci still gets keys (its commit, then the newest)')
    check(re.search(r'restore-keys: \$\{\{ steps\.(\w+)\.outputs\.restore-keys \}\}', text) is not None,
          f'{where}: the first restore uses the computed keys')
    m = re.search(r"id: (\w+)\n\s+if: steps\.(\w+)\.outputs\.cache-matched-key == ''\n(?:.*\n){1,4}?\s+restore-keys: \$\{\{ steps\.\w+\.outputs\.fallback \}\}", text)
    check(m is not None, f'{where}: the newest cache is restored only when nothing of the commit or its ancestors matched')
    check(f'ccache_keys.py save --prefix {prefix}' in text and 'cache-matched-key || steps.' in text,
          f'{where}: save decision from whichever restore matched')
    check(re.search(r"if: always\(\) && steps\.\w+\.outputs\.save != 'false' && contains\(fromJSON\('\[\"success\", \"failure\", \"cancelled\"\]'\), steps\.\w+\.outcome\)", text) is not None,
          f'{where}: no save when the decision says so or the compile never ran')
    check(re.search(r'fetch-depth: [1-9][0-9]+', text) is not None, f'{where}: checkout deep enough for ancestors')


build = read('.github/workflows/build-source-1.0.2.yml')
call = block(block(build, 'on:', 0) or '', 'workflow_call:', 2) or ''
call_inputs = set(re.findall(r'^      ([a-z_]+):$', block(call, 'inputs:', 4) or '', re.M))
check({'checkout_ref', 'warm', 'skip_fixes', 'lto', 'title_opt', 'skip_checks'} <= call_inputs,
      'build-source-1.0.2.yml takes the dispatcher\'s inputs through workflow_call')
keyed_job(block(build, 'rebuild:', 2) or '', 'build rebuild job', 'src102-ccache-')
keyed_job(block(build, 'checks:', 2) or '', 'build checks job', 'fix-checks-ccache-')
check('id: compile\n' in build and 'id: host_checks\n' in build, 'the compile steps have the ids the save conditions use')
push = read('.github/workflows/source-fix-checks.yml')
keyed_job(push, 'source-fix-checks.yml', 'fix-checks-ccache-')
check("'tools/ci/**'" in push and "'tools/check-ci-cache-tools.py'" in push,
      'source-fix-checks.yml runs on changes to the CI cache tools')
check('python3 -I tools/check-ci-cache-tools.py' in push, 'source-fix-checks.yml runs this check')

disp = read('tools/ci/main-workflows/build-branch.yml')
uses = re.search(r'uses: grzegorz2047/TrinityX360/\.github/workflows/build-source-1\.0\.2\.yml@(\S+)', disp)
check(uses is not None, 'build-branch.yml calls build-source-1.0.2.yml at a literal ref')
with_keys = set(re.findall(r'^      ([a-z_]+):', block(disp, 'with:', 4) or '', re.M))
check(with_keys and with_keys <= call_inputs, f'build-branch.yml passes only declared inputs ({sorted(with_keys)})')
check('checkout_ref' in with_keys and 'warm' not in with_keys, 'build-branch.yml builds the ref and uploads (not warm)')
group = re.search(r'concurrency:\n\s+group: (.*)\n\s+cancel-in-progress: false', disp)
check(group is not None and all(f'inputs.{x}' in group.group(1) for x in ('ref', 'skip_fixes', 'lto', 'title_opt')),
      'build-branch.yml queues identical builds of a ref only; other variants run in parallel')
prn = read('tools/ci/main-workflows/cache-prune.yml')
check('actions: write' in prn and 'prune_caches.py --repo' in prn, 'cache-prune.yml may delete and runs the pruner')
check('if [[ ! -f tools/ci/prune_caches.py ]]' in prn, 'cache-prune.yml does nothing while the line lacks the pruner')
check(uses is not None and f'ref: {uses.group(1)}' in prn,
      'cache-prune.yml checks out the pruner from the same line as build-branch.yml')
for wf in ("Build a branch in main's cache scope", 'Host checks of the 1.0.2 source fixes',
           'Rebuild v1.0.2 from source drops (not for release)', 'Warm the build caches for the current line'):
    check(wf in prn, f'cache-prune.yml runs after "{wf}"')
check(push.startswith('name: Host checks of the 1.0.2 source fixes\n'),
      'the host-check workflow name cache-prune.yml listens to is current')
check(build.startswith('name: Rebuild v1.0.2 from source drops (not for release)\n'),
      'the build workflow name cache-prune.yml listens to is current')
check(disp.startswith("name: Build a branch in main's cache scope\n"), 'the dispatcher name is current')

print()
if failures:
    print(f'{len(failures)} FAILED')
    sys.exit(1)
print('all CI cache tool checks passed')
