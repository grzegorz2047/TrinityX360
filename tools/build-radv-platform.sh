#!/usr/bin/env bash
# Build the reference RADV recipe from exact revisions in isolated caches.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
reference="$root/.deps/references/PS5_Vulkan"
export PS5_MESA_FORK="$root/.deps/references/PS5_Mesa"
export PS5_PAYLOAD_SDK_FORK="$root/.deps/references/PS5_PayloadSDK"
# PS5_Vulkan fde9e379 ("Pins: the new ids of my rewritten commits", 2026-10-05): the first commit
# whose recipe names PS5_Mesa and PS5_PayloadSDK by the ids GitHub serves since mihawk-99's history
# rewrite of that day. Its tools/build-radv.sh names Mesa 7b59ef27c1b (four VideoOut commits past
# the Mesa tree we built before, including a display mode for each buffer size: fix 227) and its
# tools/setup-native-dependencies.sh the SDK fork's b83202be73e9 (unchanged). The checks below
# keep the three pins together: a different recipe revision needs its own review.
expected_reference=fde9e3798c2ec1d8fccc90d5067cd6060490607f
reference_tree=d93ef18209196da8e8bc203882be96d95f79d956
mesa_revision=7b59ef27c1b09b9671bc4153c41940c3155c3af2
mesa_tree=35f9144adb13cc7e06ef0eb60f50d69d03225e98
sdk_revision=b83202be73e930050e00de0f1b4d9ec46c0391bf
sdk_tree=4030745bd5a0ffabc3e16f6dbeb98e8c8d8bd5fa
[[ $(git -C "$reference" rev-parse HEAD) == "$expected_reference" ]] || { echo 'Vulkan reference revision mismatch' >&2; exit 1; }
[[ $(git -C "$reference" rev-parse --verify -q "HEAD^{tree}") == "$reference_tree" ]] || { echo 'Vulkan reference tree mismatch' >&2; exit 1; }
[[ $(git -C "$PS5_MESA_FORK" rev-parse --verify -q "$mesa_revision^{tree}") == "$mesa_tree" ]] || { echo 'Mesa fork revision or tree mismatch' >&2; exit 1; }
[[ $(git -C "$PS5_PAYLOAD_SDK_FORK" rev-parse --verify -q "$sdk_revision^{tree}") == "$sdk_tree" ]] || { echo 'Payload SDK fork revision or tree mismatch' >&2; exit 1; }
# The recipe must name exactly the commits above, in one plain assignment each (no environment
# override, no second line): otherwise it would build or check out something else.
recipe_pin() {
  local file=$reference/$1 variable=$2 value=$3 lines
  [[ -f $file ]] || { echo "PS5_Vulkan $1: missing" >&2; exit 1; }
  lines=$(grep -- "^[[:space:]]*$variable=" "$file" || true)
  [[ $lines == "$variable=$value" ]] ||
    { echo "PS5_Vulkan $1 must say exactly '$variable=$value' once; it says: ${lines:-nothing}" >&2; exit 1; }
}
recipe_pin tools/build-radv.sh mesa_revision "$mesa_revision"
recipe_pin tools/setup-native-dependencies.sh sdk_revision "$sdk_revision"
mkdir -p "$reference/.deps/work"
wrapper="$reference/.deps/work/ninja-limited"
printf '#!/bin/sh\nexec ninja -j 4 "$@"\n' > "$wrapper"
chmod +x "$wrapper"
export NINJA="$wrapper" BUILD_JOBS=4
bash "$reference/tools/setup-native-dependencies.sh"
bash "$reference/tools/build-radv.sh" release
cp "$reference/.deps/native/radv-release/PROVENANCE.txt" "$root/build/radv-provenance.txt"
