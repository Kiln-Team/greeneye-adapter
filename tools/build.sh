#!/usr/bin/env bash
# Builds the mod (and dev/claim) on Linux; needs clang-cl, lld-link, ninja, cmake and the xwin SDK. usage: tools/build.sh [build dir]
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); out=${1:-$here/build}
cmake -S "$here" -B "$out" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$here/sdk/cmake/clang-cl-xwin.cmake" -DCMAKE_BUILD_TYPE=Release > "$out.configure.log" 2>&1 \
  || { tail -40 "$out.configure.log"; exit 1; }
cmake --build "$out" > "$out.build.log" 2>&1 || { grep -E "error|FAILED|undefined" "$out.build.log" | head -60; exit 1; }
grep -E "warning" "$out.build.log" | sort | uniq -c | head -20 || true
find "$out/mod" -type f | xargs ls -la
