#!/usr/bin/env bash
# ProsperoTV - Build (without sanitizers) and run the source store benchmark.
# Copyright (C) 2026 ThatGuyKalvin
# SPDX-License-Identifier: GPL-3.0-or-later
#
# usage: tools/bench-source-store.sh [folder to save in] [quick]
# It needs about 1 GB there, and removes what it wrote.

set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
tv=$(cd -- "${TV:-$root/..}" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
# shellcheck disable=SC2086
"${HOST_CXX:-clang++}" -std=c++20 -O2 ${CXXFLAGS:-} -I"$root/src" -I"$root/tests" -I"$tv/include" \
    -ffunction-sections -Wl,--gc-sections \
    "$root/tests/source_store_bench.cc" "$root/src/tv/source_store.cpp" "$root/src/tv/workers.cpp" \
    "$root/src/tv/diag.cpp" "$root/src/tv/title_keys.cpp" "$root/src/tv/channel_copy.cpp" \
    "$root/src/tv/channel_text.cpp" "$tv/src/iptv_store.cpp" "$tv/src/iptv_catalog.cpp" \
    "$tv/src/iptv_origin.cpp" -lsqlite3 -lcrypto -lpthread -o "$work/bench"
"$work/bench" "${1:-$work}" ${2:+"$2"}
