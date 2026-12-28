#!/usr/bin/env bash
# ProsperoTV - Controller and TV remote input tests against a fake pad library.
# Copyright (C) 2026 ThatGuyKalvin
# SPDX-License-Identifier: GPL-3.0-or-later
#
# usage: tools/run-input-tests.sh [GoogleTest options]
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$root"
source tools/share-ccache.sh "$root"
build="$root/build/input-tests"
mkdir -p "$build"
gtest=$(bash tools/setup-test-dependencies.sh | tail -1)
cache=$(command -v ccache || true)
sanitize=(-O1 -g "-ffile-prefix-map=$root=." -fsanitize=address,undefined -fno-omit-frame-pointer)
warnings=(-Wall -Wextra -Wpedantic -Werror)
# The shipped sources, unchanged. Only their clock is the test's: replacing the
# process's clock_gettime would also move GoogleTest's.
for source in iptv_input iptv_tv_remote; do
    $cache "${HOST_CC:-clang}" -std=c11 -D_GNU_SOURCE -Dclock_gettime=fake_clock_gettime \
        "${sanitize[@]}" "${warnings[@]}" -Iinclude -c "src/$source.c" -o "$build/$source.o"
done
objects=()
for source in tests/test_iptv_input.cpp "$gtest"/googletest/src/gtest{-all,_main}.cc; do
    objects+=("$build/$(basename "$source").o")
    printf '%s\0' -c "$source" -o "${objects[-1]}"
done > "$build/compile"
xargs -0 -n 4 -P "${BUILD_JOBS:-4}" -a "$build/compile" \
    $cache "${HOST_CXX:-clang++}" -std=c++20 "${sanitize[@]}" "${warnings[@]}" -pthread -Iinclude \
    -isystem "$gtest/googletest/include" -I"$gtest/googletest"
"${HOST_CXX:-clang++}" "${sanitize[@]}" -pthread "$build/iptv_input.o" "$build/iptv_tv_remote.o" \
    "${objects[@]}" -o "$build/input_tests"
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 "$build/input_tests" "$@"
