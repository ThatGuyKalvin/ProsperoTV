#!/usr/bin/env bash
# ProsperoTV - Pinned libcurl for the player's PC tests.
# Copyright (C) 2026 ThatGuyKalvin
# SPDX-License-Identifier: GPL-3.0-or-later
#
# The released app uses libcurl for every request. Plain HTTP is enough on the PC; zlib decodes
# the gzip a list may ask for, as on the console.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
version=8.18.0
hash=40df79166e74aa20149365e11ee4c798a46ad57c34e4f68fd13100e2c9a91946
out="$root/.deps/curl-host"
# Use the store all checkouts share (tools/deps_store.py is missing where it runs this).
[[ ! -f $root/tools/deps_store.py ]] || python3 "$root/tools/deps_store.py" link curl-host
stamp="$version zlib"
[[ ! -f $out/.complete || $(<"$out/.complete") != "$stamp" ]] || exit 0
archive="$root/.deps/curl-$version.tar.xz"
mkdir -p "$root/.deps"
if [[ ! -f $archive ]]; then
    curl --fail --silent --show-error --location --max-time 120 \
        "https://curl.se/download/curl-$version.tar.xz" -o "$archive.download"
    printf '%s  %s\n' "$hash" "$archive.download" | sha256sum --check --strict >/dev/null
    mv "$archive.download" "$archive"
fi
printf '%s  %s\n' "$hash" "$archive" | sha256sum --check --strict >/dev/null
rm -rf -- "$out"
mkdir -p "$out/source"
tar -xJf "$archive" -C "$out/source" --strip-components=1
cmake -S "$out/source" -B "$out/build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DBUILD_STATIC_LIBS=ON \
    -DCMAKE_INSTALL_PREFIX="$out/root" -DCMAKE_INSTALL_LIBDIR=lib \
    -DBUILD_CURL_EXE=OFF -DBUILD_TESTING=OFF -DBUILD_LIBCURL_DOCS=OFF \
    -DBUILD_MISC_DOCS=OFF -DENABLE_CURL_MANUAL=OFF -DHTTP_ONLY=ON \
    -DCURL_ENABLE_SSL=OFF -DCURL_USE_LIBPSL=OFF -DCURL_ZSTD=OFF -DCURL_BROTLI=OFF \
    -DCURL_ZLIB=ON -DUSE_NGHTTP2=OFF -DUSE_LIBIDN2=OFF -DCURL_USE_LIBSSH2=OFF
cmake --build "$out/build" --parallel "${BUILD_JOBS:-4}"
cmake --install "$out/build"
rm -rf -- "$out/source" "$out/build"
printf '%s\n' "$stamp" > "$out/.complete"
