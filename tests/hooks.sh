#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Hooks, names and redirected calls. The parts without Windows run on Linux with ASan and UBSan.
#   tools/run exec <worktree> --need clang-asan -- bash tests/hooks.sh
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$here/..
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

flags=(-std=c++20 -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
    -I"$root/src" -I"$root/sdk/include" -I"$root/src/host")
"${CXX:-clang++}" "${flags[@]}" "$here/hooks_test.cpp" "$root"/src/kiln/{names,same_code,callgraph,module_start,place}.cpp \
    "$root/src/record.cpp" -o "$work/hooks_test"
"$work/hooks_test"
