#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Controller input capture tests under Wine (no game).
#   /mnt/Dongus/kiln-wave/tools/run exec <worktree> --need wine --need xwin --avoid pc -- bash tests/pad.sh
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$here/..
out=${KILN_OUT:-$root/build}/greeneye-pad
mkdir -p "$out"

cmake -S "$root" -B "$out/win" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$root/sdk/cmake/clang-cl-xwin.cmake" \
    -DCMAKE_BUILD_TYPE=Release -DGREENEYE_TESTS=ON > "$out/configure.log" 2>&1 || { tail -40 "$out/configure.log"; exit 1; }
cmake --build "$out/win" --target pad_test pad_xinput pad_winmm pad_mod_a pad_mod_b pad_mod_c pad_mod_v2 pad_mod_decline pad_mod_drop > "$out/build.log" 2>&1 ||
    { grep -E "error|FAILED|undefined" "$out/build.log" | head -60; exit 1; }
grep -E "warning" "$out/build.log" | sort | uniq -c | head -20 || true

export WINEPREFIX=$out/pfx WINEDEBUG=-all WINEDLLOVERRIDES="xinput1_4=n;mscoree=;mshtml=;winedbg.exe=d"
unset DISPLAY; export WAYLAND_DISPLAY=kiln-no-display  # no window may reach a desktop
[[ -f $WINEPREFIX/system.reg ]] || { mkdir -p "$WINEPREFIX"; wine wineboot -i > /dev/null 2>&1; }

cd "$out/win/tests"
failed=0
for mode in ab ba own-jump three reload overflow no-ui server joy dll dll-reload; do
    rc=0
    timeout 120 wine pad_test.exe "$mode" > "$out/pad_$mode.log" 2>&1 || rc=$?
    grep -v "^PASS " "$out/pad_$mode.log" || true
    if [[ $rc != 0 ]]; then
        echo "pad_test $mode: exit $rc"
        failed=1
    fi
done
exit "$failed"
