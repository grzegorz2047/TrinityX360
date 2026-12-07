"""Prune the repository's GitHub Actions compiler caches (cache-prune.yml on main runs this).

A repository has 10 GB of caches; above that GitHub evicts the least recently used ones, and that
had begun to evict main's build caches, so a branch's first build compiled cold. Every build and
host-check run saves a full compiler cache (src102-ccache-*, fix-checks-ccache-*, 100-250 MB each).
This keeps:

- every cache of another prefix (RADV driver, source drops, Vulkan SDK tools): never touched;
- on main (where build-branch.yml and cache-warm.yml save them): the MAIN_KEEP most recent per
  prefix, by when they were saved or last restored (the line tip's cache is restored by every new
  branch but saved once), so a branch still finds its ancestors' caches;
- on any other ref: the newest one per prefix (a branch restores its own commits' first);

and then, while the total is above BUDGET, deletes the rest of the compiler caches least recently
used first, other refs' before main's. It never takes main's MAIN_FLOOR most recent per prefix,
nor another ref's newest one while that ref was used in the last ACTIVE_HOURS.

    GH_TOKEN=... python3 -I tools/ci/prune_caches.py --repo owner/name [--dry-run]

Needs the gh CLI with a token that may delete caches (actions: write). Standard library only.
"""
import argparse
import json
import subprocess
import sys
from datetime import datetime, timedelta, timezone

MANAGED = ('src102-ccache-', 'fix-checks-ccache-')
MAIN = 'refs/heads/main'
MAIN_KEEP = 8
MAIN_FLOOR = 3
ACTIVE_HOURS = 48
BUDGET = 9 * 1000 ** 3  # GitHub's limit is 10 GB; leave room for the next runs' saves


def prefix_of(key):
    for p in MANAGED:
        if key.startswith(p):
            return p
    return None


def when(ts):
    return datetime.fromisoformat(ts.replace('Z', '+00:00'))


def recency(c):
    return max(when(c['created_at']), when(c['last_accessed_at']))


def plan(caches, now=None, main_keep=MAIN_KEEP, main_floor=MAIN_FLOOR, budget=BUDGET,
         active_hours=ACTIVE_HOURS):
    """The caches to delete, as a list of (cache, reason), and the total left in bytes.

    caches: dicts with id, key, ref, size_in_bytes, created_at, last_accessed_at (the API's).
    """
    now = now or datetime.now(timezone.utc)
    groups = {}
    for c in caches:
        p = prefix_of(c['key'])
        if p:
            groups.setdefault((p, c['ref']), []).append(c)
    delete = {}
    protected = set()
    for (p, ref), items in groups.items():
        on_main = ref == MAIN
        items.sort(key=lambda c: (recency(c) if on_main else when(c['created_at']), c['id']),
                   reverse=True)
        keep = main_keep if on_main else 1
        if on_main:
            protected.update(c['id'] for c in items[:main_floor])
        elif recency(items[0]) >= now - timedelta(hours=active_hours):
            protected.add(items[0]['id'])
        for c in items[keep:]:
            delete[c['id']] = (c, f'beyond the {keep} kept {p}* on {ref}')
    total = sum(c['size_in_bytes'] for c in caches if c['id'] not in delete)
    if total > budget:
        rest = [c for items in groups.values() for c in items
                if c['id'] not in delete and c['id'] not in protected]
        rest.sort(key=lambda c: (c['ref'] == MAIN, recency(c), c['id']))
        for c in rest:
            if total <= budget:
                break
            delete[c['id']] = (c, f'least recently used while the total is over {budget} bytes')
            total -= c['size_in_bytes']
    return sorted(delete.values(), key=lambda d: (d[0]['ref'], d[0]['key'])), total


def gh(*args):
    return subprocess.run(['gh', *args], check=True, capture_output=True, text=True).stdout


def list_caches(repo):
    caches = []
    page = 1
    while True:
        data = json.loads(gh('api', f'repos/{repo}/actions/caches?per_page=100&page={page}'))
        batch = data.get('actions_caches', [])
        caches.extend(batch)
        if len(batch) < 100:
            return caches
        page += 1


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--repo', required=True)
    ap.add_argument('--dry-run', action='store_true')
    a = ap.parse_args(argv)
    caches = list_caches(a.repo)
    before = sum(c['size_in_bytes'] for c in caches)
    deletions, after = plan(caches)
    print(f'{len(caches)} caches, {before / 1e9:.2f} GB; deleting {len(deletions)}, '
          f'leaving {after / 1e9:.2f} GB')
    failed = 0
    for c, why in deletions:
        print(f'  delete {c["key"]} on {c["ref"]} ({c["size_in_bytes"] / 1e6:.0f} MB): {why}')
        if a.dry_run:
            continue
        try:
            gh('api', '-X', 'DELETE', f'repos/{a.repo}/actions/caches/{c["id"]}')
        except subprocess.CalledProcessError as err:
            # Already gone (another prune, or GitHub's own eviction) is fine.
            print(f'    not deleted: {err.stderr.strip() or err}')
            failed += 1
    if failed:
        print(f'{failed} deletions failed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
