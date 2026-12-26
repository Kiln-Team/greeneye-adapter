#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Hidden chat lines: wire round-trip against Kiln's real hidden_lines.h on Linux (ASan + UBSan), and the wrapper,
# Quick Deposit inner wrapper, rules, refusals, logging, threads, retired generations and older/missing services under
# Wine (UBSan in trap mode). No game.
#   tools/run exec <worktree> --need wine --need xwin --need clang-asan -- bash tests/lines.sh
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$here/..
out=${KILN_OUT:-$root/build}/greeneye-lines
mkdir -p "$out"

linux() {
    local flags=(-std=c++20 -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
        -I"$root/src" -I"$root/sdk/include" -I"$here")
    "${CXX:-clang++}" "${flags[@]}" "$here/lines_roundtrip_test.cpp" "$root/src/chat/lines.cpp" \
        -o "$out/lines_roundtrip_test"
    local failed=0
    "$out/lines_roundtrip_test" > "$out/roundtrip.log" 2>&1 || failed=1
    grep -v "^PASS " "$out/roundtrip.log" || true
    echo "lines_roundtrip_test: $(grep -c '^PASS ' "$out/roundtrip.log" || true) passed, $(grep -c '^FAIL ' "$out/roundtrip.log" || true) failed"
    return "$failed"
}

windows() {
    cmake -S "$root" -B "$out/win" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$root/sdk/cmake/clang-cl-xwin.cmake" \
        -DCMAKE_BUILD_TYPE=Release -DGREENEYE_TESTS=ON > "$out/configure.log" 2>&1 || { tail -40 "$out/configure.log"; return 1; }
    cmake --build "$out/win" --target lines_test lines_mod lines_mod2 > "$out/build.log" 2>&1 ||
        { grep -E "error|FAILED|undefined" "$out/build.log" | head -60; return 1; }
    grep -E "warning" "$out/build.log" | sort | uniq -c | head -20 || true
    export WINEPREFIX=$out/pfx WINEDEBUG=-all WINEDLLOVERRIDES="mscoree=;mshtml=;winedbg.exe=d"
    unset DISPLAY; export WAYLAND_DISPLAY=kiln-no-display  # no window may reach a desktop
    [[ -f $WINEPREFIX/system.reg ]] || { mkdir -p "$WINEPREFIX"; wine wineboot -i > /dev/null 2>&1; }
    local failed=0
    cd "$out/win/tests"
    timeout 120 wine lines_test.exe > "$out/lines_test.log" 2>&1 || { echo "lines_test: exit $?"; failed=1; }
    grep -v "^PASS " "$out/lines_test.log" || true
    echo "lines_test: $(grep -c '^PASS ' "$out/lines_test.log" || true) passed, $(grep -c '^FAIL ' "$out/lines_test.log" || true) failed"
    return "$failed"
}

failed=0
(linux) > "$out/linux.log" 2>&1 &
linux_job=$!
(windows) || failed=1
wait "$linux_job" || failed=1
cat "$out/linux.log"
exit "$failed"
