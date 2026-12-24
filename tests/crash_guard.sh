#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# The crash guard, on Linux with the sanitizers. No Windows part in it.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
"${CXX:-clang++}" -std=c++20 -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    "$here/crash_guard_test.cpp" "$here/../src/host/crash_guard.cpp" -o "$work/test"
mkdir "$work/state"
"$work/test" "$work/state"
