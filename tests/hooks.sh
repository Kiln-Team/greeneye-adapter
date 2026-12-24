#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Hooks, names and redirected calls. The parts without Windows run on Linux with ASan and UBSan; hot.cpp over a fake Kiln is
# cross-built and run under Wine (UBSan in trap mode). No game.
#   tools/run exec <worktree> --need wine --need xwin --need clang-asan -- bash tests/hooks.sh
# With a game exe it also measures the search for other callers over it (--need game-exes), and the same for a second one:
#   KILN_TEST_EXE=<enshrouded.exe> KILN_TEST_RVAS="name=0xRVA ..." \
#   KILN_TEST_EXE2=<enshrouded_server.exe> KILN_TEST_RVAS2="name=0xRVA ..." bash tests/hooks.sh
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$here/..
out=${KILN_OUT:-$root/build}/greeneye-hooks
mkdir -p "$out"

linux() {
    local flags=(-std=c++20 -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
        -I"$root/src" -I"$root/sdk/include" -I"$root/src/host")
    "${CXX:-clang++}" "${flags[@]}" "$here/hooks_test.cpp" "$root"/src/kiln/{names,same_code,callgraph,module_start,place}.cpp \
        "$root/src/record.cpp" -o "$out/hooks_test" &
    local hooks_job=$!
    # Find and Read of a mod, over a made-up game image and exe file (ported from kiln-greeneye's run.sh)
    "${CXX:-clang++}" -std=c++20 -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all \
        -I"$here/hooks_host" -I"$root/src/host" "$here/find_code_test.cpp" -o "$out/find_code_test"
    wait "$hooks_job"
    local failed=0 scenario
    "$out/hooks_test" || failed=1
    : > "$out/find.log"
    for scenario in plain short-hook r11-hook rel32-hook indirect-hook indirect-slot unreadable-slot inside-image-slot \
        inside-pattern mixed-patches duplicate unreadable mismatch truncated fallback-hook changed-file live-patch read-fault \
        allocation-failure zero-tail raw-tail relocations read-plain read-hooked read-later read-first read-dense read-notes \
        kiln-view kiln-view-none search-same; do
        "$out/find_code_test" "$scenario" >> "$out/find.log" 2>&1 || { echo "find_code_test $scenario: exit $?"; failed=1; }
    done
    grep -v -e '^PASS ' -e ' checks, 0 failed$' "$out/find.log" || true
    echo "find_code_test: $(grep -c '^PASS ' "$out/find.log" || true) passed, $(grep -c '^FAIL ' "$out/find.log" || true) failed"
    return "$failed"
}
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
if [[ -n ${KILN_TEST_EXE:-} ]]; then
    # before the other builds start, so the time it reports is its own
    "${CXX:-clang++}" -std=c++20 -O2 -Wall -Wextra -Werror -I"$root/src" "$here/callgraph_real.cpp" \
        "$root/src/kiln/callgraph.cpp" -o "$out/callgraph_real"
    # shellcheck disable=SC2086  # one argument per function
    "$out/callgraph_real" "$KILN_TEST_EXE" $KILN_TEST_RVAS || failed=1
    # shellcheck disable=SC2086
    [[ -z ${KILN_TEST_EXE2:-} ]] || "$out/callgraph_real" "$KILN_TEST_EXE2" $KILN_TEST_RVAS2 || failed=1
fi
(linux) > "$out/linux.log" 2>&1 &
linux_job=$!
(windows) || failed=1
wait "$linux_job" || failed=1
cat "$out/linux.log"
exit "$failed"
