#!/usr/bin/env bash
# ProsperoTV - Controller and TV remote input tests against a fake pad library.
# Copyright (C) 2026 ThatGuyKalvin
# SPDX-License-Identifier: GPL-3.0-or-later
#
# usage: tools/run-input-tests.sh [GoogleTest options]
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$root"
build="$root/build/input-tests"
mkdir -p "$build"
gtest=$(bash tools/setup-test-dependencies.sh | tail -1)
sanitize=(-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer)
warnings=(-Wall -Wextra -Wpedantic -Werror)
# The shipped sources, unchanged. Only their clock is the test's: replacing the
# process's clock_gettime would also move GoogleTest's.
for source in iptv_input iptv_tv_remote; do
    "${HOST_CC:-clang}" -std=c11 -D_GNU_SOURCE -Dclock_gettime=fake_clock_gettime \
        "${sanitize[@]}" "${warnings[@]}" -Iinclude -c "src/$source.c" -o "$build/$source.o"
done
"${HOST_CXX:-clang++}" -std=c++20 "${sanitize[@]}" "${warnings[@]}" -pthread -Iinclude \
    -isystem "$gtest/googletest/include" -I"$gtest/googletest" \
    tests/test_iptv_input.cpp "$build/iptv_input.o" "$build/iptv_tv_remote.o" \
    "$gtest/googletest/src/gtest-all.cc" "$gtest/googletest/src/gtest_main.cc" \
    -o "$build/input_tests"
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 "$build/input_tests" "$@"
