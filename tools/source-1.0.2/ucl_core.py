"""The PS5 port on the base of UCL's Xbox 360 core, in place of the netplay commit it grew on.

assemble.py calls build() when PS5X360_CORE=ucl (or --core ucl) asks for this core, after the usual
assembly, with every fix applied:

  base  the netplay commit assemble.py starts from (NETPLAY_COMMIT)
  ps5   that commit with the author's port and this repository's fixes: the core as assembled
  ucl   Xenia Canary with the netplay branch, at the revisions UCL pins (cores/x360/pins.env of the
        UCL commit in ucl-core/pins.env), made by UCL's own build.py

git merges ps5 and ucl over base. Where both changed the same lines, ucl-core/resolution.patch says
what stands there; it is a patch against the merge with its conflict markers. ucl-core/title.patch is
what the title needs for this core only (Dear ImGui 1.92). A fix added to the line is merged like the
others, and needs nothing here unless it touches lines of the resolution. docs/UCL-CORE.md says how
to renew the patches.

    python3 -I tools/source-1.0.2/ucl_core.py save <tree> <old tree>
writes both patches anew from a tree assembled with --core ucl --unresolved whose conflicts were
resolved, and the same assembly with the other core.
"""
import importlib.util
import os
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
DATA = HERE / 'ucl-core'
RESOLUTION = DATA / 'resolution.patch'
TITLE = DATA / 'title.patch'
CORE = '.deps/xenia-canary'
# The title's folders in an assembled tree: what title.patch may change.
TITLE_FOLDERS = ('canary', 'include', 'platform', 'port', 'reconstructed', 'src')
# Submodules of the new base the PS5 title has no use for (assemble.py's own list comes on top).
SUBMODULES_EXCLUDED = {'third_party/SDL3'}
# The merge must not depend on the settings of whoever runs it.
SETTINGS = ('core.autocrlf=false', 'advice.detachedHead=false', 'merge.conflictStyle=merge',
            'merge.renames=true', 'merge.directoryRenames=conflict', 'merge.renameLimit=20000',
            'user.name=ucl_core.py', 'user.email=ucl_core.py', 'commit.gpgSign=false')
MERGE = 'refs/ucl-core/merge'  # the merge with its markers, for save()


def no_maintenance(folder, environment):
    """Turns off the maintenance git starts in the background after a fetch, for every git the
    assembly runs. It rewrites .git/shallow of the shallow clones made here, and the next fetch then
    stops with "shallow file has changed since we read it". Submodules take no -c, so it goes into a
    global configuration of its own that includes the user's."""
    folder.mkdir(parents=True, exist_ok=True)
    config = folder / 'ucl.gitconfig'
    home = environment.get('XDG_CONFIG_HOME') or '~/.config'
    usual = [environment['GIT_CONFIG_GLOBAL']] if environment.get('GIT_CONFIG_GLOBAL') else \
        [f'{home}/git/config', '~/.gitconfig']
    if usual != [str(config)]:
        config.write_text(''.join(f'[include]\n\tpath = "{path}"\n' for path in usual)
                          + '[gc]\n\tauto = 0\n[maintenance]\n\tauto = false\n', encoding='utf-8')
    environment['GIT_CONFIG_GLOBAL'] = str(config)


def git(tree, *args, check=True, index=None, data=None):
    """What git prints, as bytes."""
    command = ['git', '-C', str(tree)]
    for setting in SETTINGS:
        command += ['-c', setting]
    env = dict(os.environ, GIT_INDEX_FILE=str(index)) if index else None
    done = subprocess.run(command + [str(a) for a in args], env=env, input=data,
                          stdout=subprocess.PIPE, check=False)
    if check and done.returncode:
        sys.exit(f'git {" ".join(map(str, args[:3]))} in {tree} failed ({done.returncode})')
    return done.stdout


def line(tree, *args, **kwargs):
    return git(tree, *args, **kwargs).decode().strip()


def read_pins(text):
    lines = (row.strip() for row in text.splitlines())
    return dict(row.split('=', 1) for row in lines if '=' in row and not row.startswith('#'))


def fetch_ucl(cache):
    """UCL's cores/x360 at the pinned commit."""
    pin = read_pins((DATA / 'pins.env').read_text(encoding='utf-8'))
    tree = cache / 'ucl'
    if not (tree / '.git').exists():
        tree.mkdir(parents=True, exist_ok=True)
        git(tree, 'init', '-q')
    git(tree, 'fetch', '-q', '--depth', '1', pin['UCL_URL'], pin['UCL_REV'])
    git(tree, 'checkout', '-q', '-f', '--detach', pin['UCL_REV'], '--')
    return tree / 'cores/x360', pin


def ucl_base(core, recipe, index):
    """The commit in `core` UCL's build.py puts its patches on, and UCL's pins."""
    spec = importlib.util.spec_from_file_location('ucl_x360_build', recipe / 'build.py')
    build = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(build)
    pin = build.pins()
    build.fetch(core, pin['XENIA_URL'], pin['XENIA_REV'])
    # build.py stages the netplay change: in an index of its own here.
    before = os.environ.get('GIT_INDEX_FILE')
    os.environ['GIT_INDEX_FILE'] = str(index)
    try:
        return build.netplay(core, pin), pin
    finally:
        if before is None:
            del os.environ['GIT_INDEX_FILE']
        else:
            os.environ['GIT_INDEX_FILE'] = before


def snapshot(tree, index, parent, message, ignored=False):
    """A commit of the working tree as it is; the index and HEAD stay as they are. `ignored`: with
    the files the core's .gitignore names (in a tree that was built, those are its products)."""
    git(tree, 'read-tree', parent, index=index)
    git(tree, 'add', '-A', *(['-f'] if ignored else []), '.', index=index)
    whole = line(tree, 'write-tree', index=index)
    return line(tree, 'commit-tree', whole, '-p', parent, '-m', message)


def keep_bytes(tree):
    """The files only the port has go into git as they are: the core's .gitattributes would turn
    the CRLF lines of some (iryoku/smaa, fix 145) into LF."""
    new = line(tree, 'ls-files', '--others', '-z').split('\0')
    attributes = tree / '.git/info/attributes'
    attributes.parent.mkdir(exist_ok=True)
    attributes.write_text(''.join(f'"/{name}" -text\n' for name in new if name), encoding='utf-8')


def merge(tree, base, ucl, ps5):
    """The tree with both sides' changes, conflict markers and all, and the files that have them."""
    git(tree, 'update-ref', 'refs/heads/ucl', ucl)  # the names the markers carry
    git(tree, 'update-ref', 'refs/heads/ps5', ps5)
    out = git(tree, 'merge-tree', '--write-tree', '--no-messages', '--name-only', '-z',
              f'--merge-base={base}', 'ucl', 'ps5', check=False).decode().split('\0')
    if len(out[0]) != 40:
        sys.exit('git merge-tree could not merge the two cores (git 2.40 or later is needed)')
    return out[0], sorted(set(filter(None, out[1:])))


def markers(tree, commit):
    """Files of `commit` that still have the merge's conflict markers."""
    found = git(tree, 'grep', '-l', '-E', '^(<<<<<<< ucl|>>>>>>> ps5)$', commit, check=False)
    return found.decode().splitlines()


def check_out(core, commit, excluded):
    """`commit` in the working tree, with the submodules it names."""
    git(core, 'checkout', '-q', '-f', '--detach', commit)
    git(core, 'clean', '-qfd')
    paths = line(core, 'config', '-f', '.gitmodules', '--get-regexp', 'path').split()[1::2]
    wanted = [path for path in paths if path not in excluded]
    git(core, 'submodule', 'sync', '-q')
    git(core, 'submodule', 'update', '-q', '--init', '--depth', '1', '--', *wanted)
    for folder in (core / 'third_party').iterdir():  # a submodule only the old base had
        if (folder / '.git').is_file() and f'third_party/{folder.name}' not in paths:
            shutil.rmtree(folder)
    return sorted(set(paths) & excluded)


def merge_cores(core, base, cache):
    """(the merge's tree, its conflicts, UCL's commit in core, UCL's pins)."""
    recipe, pin = fetch_ucl(cache)
    index = core / '.git/ucl-core.index'
    ucl, xenia = ucl_base(core, recipe, index)
    keep_bytes(core)
    ps5 = snapshot(core, index, base, 'the PS5 core', ignored=True)
    whole, conflicts = merge(core, base, ucl, ps5)
    index.unlink()
    git(core, 'update-ref', MERGE, line(core, 'commit-tree', whole, '-p', ucl, '-p', ps5, '-m', 'merge'))
    return whole, conflicts, ucl, {**pin, **xenia}


def build(out, core, base, cache, excluded, report, resolve=True):
    """Turns the assembled core of `out` into the one on UCL's base."""
    whole, conflicts, ucl, pin = merge_cores(core, base, cache)
    print(f'merged the PS5 core with UCL {pin["UCL_REV"][:9]}: both changed the same lines of '
          f'{len(conflicts)} files', flush=True)
    index = core / '.git/ucl-core.index'
    if resolve:
        git(core, 'read-tree', whole, index=index)
        done = subprocess.run(['git', '-C', str(core), 'apply', '--cached', '--whitespace=nowarn',
                               str(RESOLUTION)], env=dict(os.environ, GIT_INDEX_FILE=str(index)))
        if done.returncode:
            sys.exit(f'{RESOLUTION.name} no longer fits the merge: a fix or a pin changed lines it '
                     'resolves. Renew it as docs/UCL-CORE.md says.')
        whole = line(core, 'write-tree', index=index)
        index.unlink()
    commit = line(core, 'commit-tree', whole, '-p', ucl, '-m', 'The PS5 core on UCL\'s base')
    left = markers(core, commit)
    if resolve and left:
        sys.exit(f'conflicts that {RESOLUTION.name} does not resolve: {", ".join(left)}')
    skipped = check_out(core, commit, excluded | SUBMODULES_EXCLUDED)
    # As with the other core, HEAD is the public commit the tree is made from and the port is
    # uncommitted work on it: build.sh and SOURCES.json name that commit.
    git(core, 'reset', '-q', '--mixed', pin['XENIA_REV'])
    if resolve and TITLE.exists():
        env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(out.parent))
        subprocess.run(['git', '-c', 'core.autocrlf=false', 'apply', '--whitespace=nowarn', str(TITLE)],
                       cwd=out, env=env, check=True)
    report['core'].update({
        'name': 'ucl', 'base': f'{pin["XENIA_URL"]} {pin["XENIA_REV"]}',
        'ucl': f'{pin["UCL_URL"]} {pin["UCL_REV"]}',
        'netplay': f'{pin["NETPLAY_URL"]} {pin["NETPLAY_REV"]}',
        'ps5_port_base': report['core']['base'],
        'merged': ['tools/source-1.0.2/ucl-core/resolution.patch', 'tools/source-1.0.2/ucl-core/title.patch'],
        'conflicts': conflicts, 'submodules_excluded': skipped,
        'changed_files': git(core, 'status', '--porcelain').count(b'\n')})


def save(out, old):
    """Writes resolution.patch from the resolved core of `out` (made by merge) and title.patch from
    the title files `out` has different from `old`, the same assembly with the other core."""
    core = out / CORE
    index = core / '.git/ucl-core.index'
    resolved = snapshot(core, index, MERGE, 'resolved')
    index.unlink()
    left = markers(core, resolved)
    if left:
        sys.exit(f'still unresolved: {", ".join(left)}')
    RESOLUTION.write_bytes(git(core, 'diff', '--binary', '--no-renames', '--no-ext-diff', MERGE, resolved))
    patch = b''
    for folder in TITLE_FOLDERS:
        done = subprocess.run(['git', '-c', 'core.autocrlf=false', 'diff', '--no-index', '--no-ext-diff',
                               '--no-renames', '--no-prefix', f'a/{folder}', f'b/{folder}'],
                              cwd=pair(out, old), stdout=subprocess.PIPE)
        patch += done.stdout
    TITLE.write_bytes(patch)
    print(f'{RESOLUTION}: {RESOLUTION.stat().st_size} bytes\n{TITLE}: {TITLE.stat().st_size} bytes')


def pair(out, old):
    """A folder with a/ = the old tree and b/ = the new one, so the patch gets its usual paths."""
    folder = out / 'build/ucl-core-pair'
    folder.mkdir(parents=True, exist_ok=True)
    for name, target in (('a', old), ('b', out)):
        link = folder / name
        if link.is_symlink():
            link.unlink()
        link.symlink_to(target, target_is_directory=True)
    return folder


def main():
    if len(sys.argv) == 4 and sys.argv[1] == 'save':
        save(Path(sys.argv[2]).resolve(), Path(sys.argv[3]).resolve())
        return
    print(__doc__, file=sys.stderr)
    sys.exit(2)


if __name__ == '__main__':
    main()
