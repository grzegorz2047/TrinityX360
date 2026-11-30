"""TEST ONLY guard of fix 236 (the memexport touch probe).

    python3 -I tools/check-memexport-probe-label.py [--tree <assembled tree>]

Fix 236 (tools/source-1.0.2/fixes/236-memexport-touch-probe.patch) is a test-only counter: it
lives only on a test branch and must never reach a candidate or a release. When its patch is in
the stack, this check fails if any of these is a candidate or release label (`*_candidate_<n>`
or a plain `X.Y.Z[.W]`):
  * tools/source-1.0.2/BUILD_VERSION;
  * the assembled tree's VERSION (with --tree);
  * the PS5X360_BUILD_VERSION environment variable.
The header's static_assert (xbox360ps5/memexport_probe.hpp) refuses the same labels at compile
time, and the probe stays off at run time under one.
"""
import argparse
import os
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
SHIPPING = re.compile(r'(_candidate_\d+$)|(^\d+\.\d+\.\d+(\.\d+)?$)')


def shipping(label):
    return bool(label) and bool(SHIPPING.search(label.strip()))


def self_test():
    for label in ('1.0.8', '1.0.4.2', '1.0.8_candidate_9', '1.0.7_candidate_1'):
        assert shipping(label), label
    for label in ('1.0.8-work-halo-235', '1.0.8-work-fix235-236', '1.0', '', '1.0.8-rc1',
                  '1.0.8_candidate_', '1.0.8-work-integration8'):
        assert not shipping(label), label


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--tree', type=Path)
    args = parser.parse_args()
    self_test()
    fixes = REPO / 'tools/source-1.0.2/fixes'
    if not list(fixes.glob('236-*.patch')):
        print('check-memexport-probe-label: fix 236 is not in the stack, nothing to check')
        return 0
    labels = []
    build_version = REPO / 'tools/source-1.0.2/BUILD_VERSION'
    if build_version.exists():
        labels.append(('tools/source-1.0.2/BUILD_VERSION', build_version.read_text().strip()))
    if args.tree and (args.tree / 'VERSION').exists():
        labels.append(('the tree\'s VERSION', (args.tree / 'VERSION').read_text().strip()))
    if os.environ.get('PS5X360_BUILD_VERSION'):
        labels.append(('PS5X360_BUILD_VERSION', os.environ['PS5X360_BUILD_VERSION'].strip()))
    bad = [(where, label) for where, label in labels if shipping(label)]
    for where, label in bad:
        print(f'FAIL: {where} is "{label}", a candidate or release label, but fix 236 is a '
              'TEST ONLY probe: remove fixes/236-*.patch from candidate and release branches')
    if bad:
        return 1
    print('check-memexport-probe-label: ok (' +
          ', '.join(f'{where} "{label}"' for where, label in labels) + ')')
    return 0


if __name__ == '__main__':
    sys.exit(main())
