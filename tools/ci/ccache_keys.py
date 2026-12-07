"""Compiler cache keys and the save decision for the CI workflows (build-source-1.0.2.yml,
source-fix-checks.yml).

GitHub scopes caches by branch: a run restores its own branch's caches and main's, never a
sibling's. Test builds go through build-branch.yml on main, so their caches are saved in main's
scope, where every branch can restore them. A cache is keyed by the commit it was built from,
<prefix><sha>-<run id>-<attempt>, and a run restores, in order: an earlier run of the same commit,
then the nearest ancestors' caches (a branch cut from another branch, or from the line, finds its
parent's objects), looked up in its own branch's scope and then in main's. Only when none of those
matches does a second restore take the newest cache of the prefix (the `fallback` output), so a
branch's own older cache never shadows main's cache of its parent. actions/cache takes at most 10
keys (the key and 9 restore keys).

A run saves its cache only when it compiled something (ccache misses) or when no cache of its
own commit was restored: re-running a commit whose objects are all cached adds nothing.

    python3 -I tools/ci/ccache_keys.py keys --prefix src102-ccache- --run-id 123-1
    python3 -I tools/ci/ccache_keys.py save --prefix src102-ccache- --sha <sha> \\
        --matched-key <restored key> --stats <file with ccache --print-stats or ccache -s>

Both write name=value lines to $GITHUB_OUTPUT (when set) and print what they decided.
Standard library only.
"""
import argparse
import os
import re
import subprocess
import sys

MAX_KEYS = 10  # actions/cache: the key and at most 9 restore keys


def cache_keys(prefix, sha, run_id, ancestors):
    """The save key and the restore keys: the commit's own, then its ancestors' nearest first.

    ancestors: the commit's ancestors, nearest first (git rev-list order without the commit).
    The bare prefix is not among them: it is the separate fallback restore.
    """
    if not prefix or not sha or not str(run_id):
        raise ValueError('prefix, sha and run id are needed')
    key = f'{prefix}{sha}-{run_id}'
    restore = [f'{prefix}{sha}-']
    seen = {sha}
    for ancestor in ancestors:
        if 1 + len(restore) >= MAX_KEYS:
            break
        if ancestor and ancestor not in seen:
            seen.add(ancestor)
            restore.append(f'{prefix}{ancestor}-')
    assert 1 + len(restore) <= MAX_KEYS
    return key, restore


def parse_misses(text):
    """ccache's miss count from `ccache --print-stats` (cache_miss) or `ccache -s` (Misses: N).

    None when neither is there.
    """
    for line in text.splitlines():
        parts = line.strip().split('\t')
        if len(parts) == 2 and parts[0] == 'cache_miss' and parts[1].strip().isdigit():
            return int(parts[1])
    m = re.search(r'^\s*Misses:\s*(\d+)', text, re.M)
    if m:
        return int(m.group(1))
    return None


def should_save(prefix, sha, matched_key, misses):
    """Save unless nothing was compiled and the restored cache is already this commit's."""
    own = bool(matched_key) and matched_key.startswith(f'{prefix}{sha}-')
    if misses is None:
        return True, 'miss count unknown'
    if misses > 0:
        return True, f'{misses} misses'
    if not own:
        return True, ('no misses, but the restored cache is not this commit\'s '
                      f'({matched_key or "none"})')
    return False, f'no misses and the restored cache is this commit\'s ({matched_key})'


def ancestors_from_git(count):
    try:
        out = subprocess.run(['git', 'rev-list', '--topo-order', f'--max-count={count + 1}', 'HEAD'],
                             check=True, capture_output=True, text=True).stdout.split()
    except (OSError, subprocess.CalledProcessError) as err:
        print(f'git rev-list failed ({err}); restoring by the bare prefix only', file=sys.stderr)
        return None, []
    return (out[0] if out else None), out[1:]


def write_outputs(pairs):
    path = os.environ.get('GITHUB_OUTPUT')
    if not path:
        return
    with open(path, 'a', encoding='utf-8') as f:
        for name, value in pairs:
            if '\n' in value:
                f.write(f'{name}<<CCACHE_KEYS_EOF\n{value}\nCCACHE_KEYS_EOF\n')
            else:
                f.write(f'{name}={value}\n')


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    sub = ap.add_subparsers(dest='cmd', required=True)
    k = sub.add_parser('keys')
    k.add_argument('--prefix', required=True)
    k.add_argument('--run-id', required=True, help='the run id and attempt, e.g. 123-1')
    k.add_argument('--sha', help='default: git rev-parse HEAD')
    k.add_argument('--ancestors', help='comma-separated, nearest first; default: git rev-list')
    s = sub.add_parser('save')
    s.add_argument('--prefix', required=True)
    s.add_argument('--sha', required=True)
    s.add_argument('--matched-key', default='')
    s.add_argument('--stats', required=True, help='file with ccache --print-stats or ccache -s output')
    a = ap.parse_args(argv)

    if a.cmd == 'keys':
        if a.ancestors is not None:
            sha, ancestors = a.sha, [x for x in a.ancestors.split(',') if x]
        else:
            head, ancestors = ancestors_from_git(MAX_KEYS)
            sha = a.sha or head
        if not sha:
            print('no commit to key the cache by', file=sys.stderr)
            return 1
        key, restore = cache_keys(a.prefix, sha, a.run_id, ancestors)
        print(f'cache key {key}')
        for r in restore:
            print(f'  restore {r}')
        print(f'  then, only if none of those matched: {a.prefix} (the newest)')
        write_outputs([('sha', sha), ('key', key), ('restore-keys', '\n'.join(restore)),
                       ('fallback', a.prefix)])
        return 0

    try:
        with open(a.stats, encoding='utf-8', errors='replace') as f:
            text = f.read()
    except OSError:
        text = ''
    misses = parse_misses(text)
    save, why = should_save(a.prefix, a.sha, a.matched_key, misses)
    print(f'{"save" if save else "skip saving"} the compiler cache: {why}')
    write_outputs([('save', 'true' if save else 'false'),
                   ('misses', '' if misses is None else str(misses))])
    return 0


if __name__ == '__main__':
    sys.exit(main())
