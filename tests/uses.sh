#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Used-function binding (src/kiln/uses.*) with a stand-in function service under Wine (uses_test.cpp). No game.
#   tools/run exec <worktree> --need wine --need xwin -- bash tests/uses.sh
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$here/..
out=${KILN_OUT:-$root/build}/greeneye-uses
mkdir -p "$out"
cmake -S "$root" -B "$out/win" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$root/sdk/cmake/clang-cl-xwin.cmake" \
    -DCMAKE_BUILD_TYPE=Release -DGREENEYE_TESTS=ON > "$out/configure.log" 2>&1 || { tail -40 "$out/configure.log"; exit 1; }
cmake --build "$out/win" --target uses_test > "$out/build.log" 2>&1 ||
    { grep -E "error|FAILED|undefined" "$out/build.log" | head -60; exit 1; }
grep -E "warning" "$out/build.log" | sort | uniq -c | head -20 || true
export WINEPREFIX=$out/pfx WINEDEBUG=-all WINEDLLOVERRIDES="mscoree=;mshtml=;winedbg.exe=d"
unset DISPLAY; export WAYLAND_DISPLAY=kiln-no-display  # no window may reach a desktop
[[ -f $WINEPREFIX/system.reg ]] || { mkdir -p "$WINEPREFIX"; wine wineboot -i > /dev/null 2>&1; }
cd "$out/win/tests"
timeout 120 wine uses_test.exe
