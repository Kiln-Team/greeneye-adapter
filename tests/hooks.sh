#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Hooks, names and redirected calls. The parts without Windows run on Linux with ASan and UBSan; hot.cpp over a fake Kiln is
# cross-built and run under Wine (UBSan in trap mode). No game.
#   tools/run exec <worktree> --need wine --need xwin --need clang-asan -- bash tests/hooks.sh
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$here/..
out=${KILN_OUT:-$root/build}/greeneye-hooks
mkdir -p "$out"

linux() {
    local flags=(-std=c++20 -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
        -I"$root/src" -I"$root/sdk/include" -I"$root/src/host")
    "${CXX:-clang++}" "${flags[@]}" "$here/hooks_test.cpp" "$root"/src/kiln/{names,same_code,callgraph,module_start,place}.cpp \
        "$root/src/record.cpp" -o "$out/hooks_test"
    "$out/hooks_test"
}
linux > "$out/linux.log" 2>&1 &
linux_job=$!

windows() {
    cmake -S "$root" -B "$out/win" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$root/sdk/cmake/clang-cl-xwin.cmake" \
        -DCMAKE_BUILD_TYPE=Release -DGREENEYE_TESTS=ON > "$out/configure.log" 2>&1 || { tail -40 "$out/configure.log"; return 1; }
    cmake --build "$out/win" --target hooks_hot_test hooks_retire_test hooks_test_dll hooks_test_dll2 > "$out/build.log" 2>&1 ||
        { grep -E "error|FAILED|undefined" "$out/build.log" | head -60; return 1; }
    grep -E "warning" "$out/build.log" | sort | uniq -c | head -20 || true
    export WINEPREFIX=$out/pfx WINEDEBUG=-all WINEDLLOVERRIDES="mscoree=;mshtml=;winedbg.exe=d"
    unset DISPLAY; export WAYLAND_DISPLAY=kiln-no-display  # no window may reach a desktop
    [[ -f $WINEPREFIX/system.reg ]] || { mkdir -p "$WINEPREFIX"; wine wineboot -i > /dev/null 2>&1; }
    local failed=0
    cd "$out/win/tests"
    local t
    for t in hooks_hot_test hooks_retire_test; do
        timeout 120 wine $t.exe > "$out/$t.log" 2>&1 || { echo "$t: exit $?"; failed=1; }
        grep -v "^PASS " "$out/$t.log" || true
        echo "$t: $(grep -c '^PASS ' "$out/$t.log" || true) passed, $(grep -c '^FAIL ' "$out/$t.log" || true) failed"
        # where a crash happened
        grep -E '^(frame|crash)' "$out/$t.log" | grep -oE '(at|frame) 0000000140[0-9A-F]*' | while read -r _ at; do
            llvm-symbolizer --obj=$t.exe --functions=short "0x$at" | head -2 | tr '\n' ' '; echo
        done
    done
    return "$failed"
}
failed=0
(windows) || failed=1
wait "$linux_job" || failed=1
cat "$out/linux.log"
exit "$failed"
