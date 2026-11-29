#!/usr/bin/env bash
# Build the reference RADV recipe from exact revisions in isolated caches.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
reference="$root/.deps/references/PS5_Vulkan"
export PS5_MESA_FORK="$root/.deps/references/PS5_Mesa"
export PS5_PAYLOAD_SDK_FORK="$root/.deps/references/PS5_PayloadSDK"
expected_reference=3f3ee69607013b345d2baa6d6a37c86745649a08
# PS5_Mesa and PS5_PayloadSDK by the ids GitHub serves since mihawk-99's history rewrite of
# 2026-10-05 (same files, message and dates as the old 0b2d6d1a61d9 and 95c08f27386f, which are
# no longer on any branch). The tree ids are those of the old commits: the content is unchanged.
mesa_revision=504adad77f969258b6deffd4ae85902fb66135aa
mesa_tree=b401dd617673a9846b77e8b91ab21670ca686869
sdk_revision=b83202be73e930050e00de0f1b4d9ec46c0391bf
sdk_tree=4030745bd5a0ffabc3e16f6dbeb98e8c8d8bd5fa
[[ $(git -C "$reference" rev-parse HEAD) == "$expected_reference" ]] || { echo 'Vulkan reference revision mismatch' >&2; exit 1; }
[[ $(git -C "$PS5_MESA_FORK" rev-parse --verify -q "$mesa_revision^{tree}") == "$mesa_tree" ]] || { echo 'Mesa fork revision or tree mismatch' >&2; exit 1; }
[[ $(git -C "$PS5_PAYLOAD_SDK_FORK" rev-parse --verify -q "$sdk_revision^{tree}") == "$sdk_tree" ]] || { echo 'Payload SDK fork revision or tree mismatch' >&2; exit 1; }
# The recipe at that revision still names the old ids; point it at the new ones.
bash "$root/tools/repin-radv-recipe.sh" "$reference" "$mesa_revision" "$sdk_revision"
mkdir -p "$reference/.deps/work"
wrapper="$reference/.deps/work/ninja-limited"
printf '#!/bin/sh\nexec ninja -j 4 "$@"\n' > "$wrapper"
chmod +x "$wrapper"
export NINJA="$wrapper" BUILD_JOBS=4
bash "$reference/tools/setup-native-dependencies.sh"
bash "$reference/tools/build-radv.sh" release
cp "$reference/.deps/native/radv-release/PROVENANCE.txt" "$root/build/radv-provenance.txt"
