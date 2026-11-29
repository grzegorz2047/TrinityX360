#!/usr/bin/env bash
# Point the reference RADV recipe (PS5_Vulkan 3f3ee69, run by tools/build-radv-platform.sh) at the
# current ids of its PS5_Mesa and PS5_PayloadSDK commits.
#
# On 2026-10-05 mihawk-99 rewrote the history of those repositories (author e-mail only): every
# commit got a new id with the same files, message and dates, and the old ids are no longer on
# any branch. PS5_Vulkan 3f3ee69 still names the old ids in two lines,
#   tools/build-radv.sh                 mesa_revision=<id>
#   tools/setup-native-dependencies.sh  sdk_revision=<id>
# and checks that the fork checkout has them, so a fresh fetch of the new ids alone fails there.
# This rewrites only those two lines, from the old id to the new one; build-radv-platform.sh has
# already checked that the new commits carry the same trees. It does nothing when a line already
# names the new id, and it fails without touching the file when the line is anything else (a
# different recipe revision needs its own review, not this mapping).
#
# usage: tools/repin-radv-recipe.sh <PS5_Vulkan checkout> <new Mesa id> <new SDK id>
set -euo pipefail
[[ $# -eq 3 ]] || { echo "usage: $0 <PS5_Vulkan checkout> <new Mesa id> <new SDK id>" >&2; exit 2; }
reference=$1 mesa_new=$2 sdk_new=$3
old_mesa=0b2d6d1a61d9bbf89cf8beb88a696144f67c61f8
old_sdk=95c08f27386fc698f6bbe21dde3030140a41d10b

# Prints "done" when the file already names the new id, "change" when it has exactly one old line;
# anything else stops the script. Both files are checked before either is written.
plan() {
  local file=$1 var=$2 old=$3 new=$4 count
  [[ $new =~ ^[0-9a-f]{40}$ ]] || { echo "$var: '$new' is not a 40-hex commit id" >&2; exit 1; }
  [[ -f $file ]] || { echo "$file: missing" >&2; exit 1; }
  if [[ $(grep -cx -- "$var=$new" "$file" || true) == 1 && $(grep -c -- "^$var=" "$file" || true) == 1 ]]; then
    echo done
    return 0
  fi
  count=$(grep -cx -- "$var=$old" "$file" || true)
  [[ $count == 1 && $(grep -c -- "^$var=" "$file" || true) == 1 ]] ||
    { echo "$file: expected exactly one line '$var=$old', found $count" >&2; exit 1; }
  echo change
}

repin() {
  local file=$1 var=$2 old=$3 new=$4 action=$5
  [[ $action == change ]] || return 0
  sed -i "s/^$var=$old\$/$var=$new/" "$file"
  grep -qx -- "$var=$new" "$file" || { echo "$file: re-pin of $var failed" >&2; exit 1; }
  echo "==> [repin] $var ${old:0:12} -> ${new:0:12} in ${file#"$reference"/}"
}

radv="$reference/tools/build-radv.sh"
setup="$reference/tools/setup-native-dependencies.sh"
radv_action=$(plan "$radv" mesa_revision "$old_mesa" "$mesa_new")
setup_action=$(plan "$setup" sdk_revision "$old_sdk" "$sdk_new")
repin "$radv" mesa_revision "$old_mesa" "$mesa_new" "$radv_action"
repin "$setup" sdk_revision "$old_sdk" "$sdk_new" "$setup_action"
