#!/usr/bin/env bash
# ProsperoTV - Static libcurl with HTTP/2 and HTTP/3 for the PS5 title.
# Copyright (C) 2026 ThatGuyKalvin
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
sdk="$root/.deps/native/ps5-payload-sdk"
ports=$(bash "$root/tools/setup-pacbrew-dependencies.sh" --all)/user/homebrew
work="$root/.deps/http-ps5"
prefix="$work/root"
stamp=$(cat "${BASH_SOURCE[0]}" "$root/tools/setup-"{native,pacbrew}-dependencies.sh | sha256sum | cut -d' ' -f1)

build() {
    local name=$1 hash=$2 url=$3
    shift 3
    local archive="$work/$name.tar.xz" source="$work/src/$name"
    if [[ ! -f $archive ]]; then
        curl -fsSL --retry 3 --max-time 120 "$url/$name.tar.xz" -o "$archive.part"
        printf '%s  %s\n' "$hash" "$archive.part" | sha256sum --check --strict
        mv "$archive.part" "$archive"
    fi
    printf '%s  %s\n' "$hash" "$archive" | sha256sum --check --strict
    tar -xJf "$archive" -C "$work/src"
    cmake -S "$source" -B "$work/build/$name" "${options[@]}" "$@"
    cmake --build "$work/build/$name" --parallel "${BUILD_JOBS:-4}"
    cmake --install "$work/build/$name"
    cp "$source/COPYING" "$prefix/licenses/$name.txt"
}

if [[ ! -f $prefix/.complete || $(<"$prefix/.complete") != "$stamp" ]]; then
    rm -rf -- "$work/src" "$work/build" "$prefix"
    mkdir -p "$work/src" "$prefix/licenses"
    export PKG_CONFIG_LIBDIR="$prefix/lib/pkgconfig" PKG_CONFIG_PATH=
    options=(-G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$prefix"
        -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_POSITION_INDEPENDENT_CODE=ON
        -DBUILD_TESTING=OFF -DBUILD_SHARED_LIBS=OFF -DCMAKE_SYSTEM_NAME=FreeBSD
        -DCMAKE_SYSTEM_PROCESSOR=x86_64 -DCMAKE_C_COMPILER="$sdk/bin/prospero-clang"
        -DCMAKE_CXX_COMPILER="$sdk/bin/prospero-clang++" -DCMAKE_AR="$sdk/bin/prospero-ar"
        -DCMAKE_RANLIB="$sdk/bin/prospero-ranlib" -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY
        -DCMAKE_FIND_ROOT_PATH="$prefix;$ports;$sdk/target" -DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=ONLY
        -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=ONLY -DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY
        -DCMAKE_PREFIX_PATH="$prefix;$ports" -DOPENSSL_INCLUDE_DIR="$ports/include"
        -DOPENSSL_SSL_LIBRARY="$ports/lib/libssl.a" -DOPENSSL_CRYPTO_LIBRARY="$ports/lib/libcrypto.a")
    build nghttp2-1.72.0 19c0d906518f5bdd83d15a682380c5feada51af719ba80060d0d8b770ee7ef6e \
        https://github.com/nghttp2/nghttp2/releases/download/v1.72.0 \
        -DENABLE_LIB_ONLY=ON -DBUILD_STATIC_LIBS=ON -DENABLE_FAILMALLOC=OFF
    build nghttp3-1.20.0 f1a1e398cf4351e9f9949165cb8e5051888762e1c69dc0b0d47deb348d1d7864 \
        https://github.com/ngtcp2/nghttp3/releases/download/v1.20.0 \
        -DENABLE_LIB_ONLY=ON -DENABLE_STATIC_LIB=ON -DENABLE_SHARED_LIB=OFF
    # The SDK headers declare functions outside the title's reviewed imports.
    # Select the portable secure clear in both ngtcp2 and curl.
    options+=(-DHAVE_EXPLICIT_BZERO=0 -DHAVE_MEMSET_S=0)
    build ngtcp2-1.27.0 47a45831928b84f6829834326820b25ecc5728a4971dd1b0cbd7dd4aed99c4d7 \
        https://github.com/ngtcp2/ngtcp2/releases/download/v1.27.0 \
        -DENABLE_LIB_ONLY=ON -DENABLE_STATIC_LIB=ON -DENABLE_SHARED_LIB=OFF -DENABLE_OPENSSL=ON
    # The console socket shims do not support batched datagrams or interface lookup.
    protocols=()
    for protocol in DICT FILE FTP GOPHER IMAP IPFS LDAP LDAPS MQTT POP3 RTSP SMTP TELNET TFTP WEBSOCKETS; do
        protocols+=("-DCURL_DISABLE_$protocol=ON")
    done
    build curl-8.24.0 fc2186817a3966cc99567da5d7284bcd5ed0538d654a634f666ebeeeebe4b174 \
        https://curl.se/download "${protocols[@]}" -DBUILD_CURL_EXE=OFF -DBUILD_STATIC_LIBS=ON \
        -DBUILD_LIBCURL_DOCS=OFF -DBUILD_MISC_DOCS=OFF -DENABLE_CURL_MANUAL=OFF \
        -DHAVE_SENDMMSG=0 -DHAVE_SENDMSG=0 -DHAVE_GETIFADDRS=0 -DHAVE_IF_NAMETOINDEX=0 \
        -DENABLE_IPV6=OFF -DENABLE_UNIX_SOCKETS=OFF -DCURL_DISABLE_SOCKETPAIR=ON \
        -DCURL_USE_PKGCONFIG=OFF -DCURL_USE_OPENSSL=ON -DENABLE_THREADED_RESOLVER=ON \
        -DCURL_ZSTD=ON -DCURL_ZLIB=ON -DCURL_BROTLI=OFF -DUSE_LIBIDN2=OFF \
        -DCURL_USE_LIBSSH2=OFF -DUSE_NGHTTP2=ON -DUSE_NGTCP2=ON
    for backend in NGHTTP2 NGHTTP3 NGTCP2; do
        grep -q "^#define USE_$backend " "$work/build/curl-8.24.0/lib/curl_config.h"
    done
    printf '%s\n' "$stamp" > "$prefix/.complete"
fi
mkdir -p "$root/assets/licenses"
cp "$prefix"/licenses/*.txt "$root/assets/licenses/"
