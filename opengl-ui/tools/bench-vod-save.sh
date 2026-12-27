#!/usr/bin/env bash
# ProsperoTV - Build (without sanitizers) and run the on-demand save benchmark.
# Copyright (C) 2026 ThatGuyKalvin
# SPDX-License-Identifier: GPL-3.0-or-later
#
# usage: tools/bench-vod-save.sh [folder to save in]
# CXXFLAGS=-DPTV_BENCH_SPLIT_SAVE measures a tree from before the single write.

set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
tv=$(cd -- "${TV:-$root/..}" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
# shellcheck disable=SC2086
"${HOST_CXX:-clang++}" -std=c++20 -O2 ${CXXFLAGS:-} -I"$root/src" -I"$root/host" -I"$root/tests" \
    -I"$tv/include" -ffunction-sections -Wl,--gc-sections \
    "$root/tests/vod_save_bench.cc" "$root/src/tv/vod_details.cpp" "$root/src/tv/diag.cpp" \
    "$tv/src/iptv_store.cpp" "$tv/src/iptv_catalog.cpp" "$tv/src/iptv_origin.cpp" \
    -lsqlite3 -lcrypto -lpthread -o "$work/bench"
"$work/bench" "${1:-$work}"
