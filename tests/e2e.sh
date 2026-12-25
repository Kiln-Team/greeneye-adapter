#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# The built greeneye-adapter.dll from start to end under Wine, with a stand-in game, Kiln and mod (e2e_test.cpp). No game.
#   tools/run exec <worktree> --need wine --need xwin -- bash tests/e2e.sh
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$here/..
out=${KILN_OUT:-$root/build}/greeneye-e2e
mkdir -p "$out"
cmake -S "$root" -B "$out/win" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$root/sdk/cmake/clang-cl-xwin.cmake" \
    -DCMAKE_BUILD_TYPE=Release -DGREENEYE_TESTS=ON > "$out/configure.log" 2>&1 || { tail -40 "$out/configure.log"; exit 1; }
cmake --build "$out/win" --target e2e_test e2e_mod e2e_crash e2e_fail > "$out/build.log" 2>&1 ||
    { grep -E "error|FAILED|undefined" "$out/build.log" | head -60; exit 1; }
grep -E "warning" "$out/build.log" | sort | uniq -c | head -20 || true
export WINEPREFIX=$out/pfx WINEDEBUG=-all WINEDLLOVERRIDES="mscoree=;mshtml=;winedbg.exe=d"
unset DISPLAY; export WAYLAND_DISPLAY=kiln-no-display  # no window may reach a desktop
[[ -f $WINEPREFIX/system.reg ]] || { mkdir -p "$WINEPREFIX"; wine wineboot -i > /dev/null 2>&1; }
cd "$out/win/tests"
rc=0
timeout 120 wine e2e_test.exe crash || rc=$?
[[ $rc == 77 ]] || { echo "FAIL the first start should end with 77, not $rc"; exit 1; }
echo "PASS a mod closed the game while it started"
timeout 120 wine e2e_test.exe run
for part in other-host old-kiln loader-first no-guard in-place; do timeout 120 wine e2e_test.exe $part; done
