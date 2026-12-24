#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# The record and report side on the host, with ASan and UBSan: record, code changes, import tables, report
# (record_test.cpp), what a mod's imports do once bound (record_bind_test.cpp, on fake_win/), kiln_greeneye_bridge's
# logic (record_bridge_test.cpp, Kiln's own test; again under TSan) and tools/knowledge.py (record_knowledge_test.py).
# GREENEYE_MOD_DLLS=<dir>: also read the import tables of the released mod DLLs there.
set -euo pipefail
cd "$(dirname "$0")/.."
out=build/record-tests
mkdir -p "$out"
cxx=${CXX:-clang++}
flags=(-std=c++20 -g -O1 -Wall -Wextra -pthread -Isrc -Isrc/host -Isdk/include)
asan=(-fsanitize=address,undefined -fno-sanitize-recover=all)

"$cxx" "${flags[@]}" -Werror "${asan[@]}" tests/record_test.cpp src/record.cpp src/imports/patches.cpp \
    src/imports/pe_imports.cpp src/report/report.cpp -o "$out/record_test" &
jobs=($!)
"$cxx" "${flags[@]}" -Werror "${asan[@]}" -Itests/fake_win tests/record_bind_test.cpp src/imports/bind.cpp \
    src/imports/patches.cpp src/imports/pe_imports.cpp src/record.cpp -o "$out/record_bind_test" &
jobs+=($!)
"$cxx" "${flags[@]}" "${asan[@]}" tests/record_bridge_test.cpp -o "$out/record_bridge_test" &
jobs+=($!)
"$cxx" "${flags[@]}" -fsanitize=thread tests/record_bridge_test.cpp -o "$out/record_bridge_tsan_test" &
jobs+=($!)
for job in "${jobs[@]}"; do wait "$job"; done

failed=0
"$out/record_test" knowledge || failed=1
"$out/record_bind_test" || failed=1
"$out/record_bridge_test" || failed=1
"$out/record_bridge_tsan_test" || failed=1
python3 -I -B tests/record_knowledge_test.py || failed=1
exit "$failed"
