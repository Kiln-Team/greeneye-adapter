#!/usr/bin/env bash
# Takes Kiln's native ABI headers, the CMake toolchain and the JSON header from a Kiln checkout into sdk/.
# usage: tools/sync-kiln.sh <kiln checkout>
# The mod targets Kiln 1.0, whose SDK package is not out yet. Once it is, build against the package's native/ folder instead.
set -euo pipefail
kiln=$1; here=$(cd "$(dirname "$0")/.." && pwd)
rm -rf "$here/sdk/include" "$here/sdk/cmake"
mkdir -p "$here/sdk/include/nlohmann" "$here/sdk/cmake"
cp -r "$kiln"/native/core/abi/. "$here/sdk/include/"
cp "$kiln"/native/third_party/nlohmann/json.hpp "$here/sdk/include/nlohmann/"
cp "$kiln"/managed/Kiln.Sdk/native/cmake/{KilnPlugin,clang-cl-xwin}.cmake "$here/sdk/cmake/"
git -C "$kiln" log -1 --format='Kiln %H (%cd)' --date=iso > "$here/sdk/SOURCE.txt"
cat "$here/sdk/SOURCE.txt"
