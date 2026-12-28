#!/usr/bin/env bash
# ProsperoTV - Run the real player on this PC against a stand-in decoder and stream server.
# Copyright (C) 2026 ThatGuyKalvin
# SPDX-License-Identifier: GPL-3.0-or-later
#
# usage: tools/run-player-tests.sh [gtest arguments]
#
# The player, its decoder backend and its libcurl HTTP code are compiled as the released build
# compiles them (tests/player/patch_player_tree.py). tests/player/console.cpp stands in for the
# system calls below them. Everything runs under AddressSanitizer and UBSan.
#
# PLAYER_TEST_SPEED    how many times faster than real time the console's clock runs (5)
# PLAYER_TEST_SHARDS   processes that share the suite when no arguments are given (4)
# PLAYER_TEST_NO_RUN=1 only builds
#
# Tests named DISABLED_ show defects the player still has: --gtest_also_run_disabled_tests.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$root"
source tools/share-ccache.sh "$root"
build="$root/build/player-tests"
tree="$build/tree"
fixtures="$build/fixtures"
mkdir -p "$build/obj" "$root/.deps"
for command in cmake curl ffmpeg ninja python3; do
    command -v "$command" >/dev/null || { echo "missing required command: $command" >&2; exit 2; }
done

if ! BUILD_JOBS="${BUILD_JOBS:-4}" bash tools/setup-audio-dependencies.sh host > "$build/dependencies.log" 2>&1; then
    tail -60 "$build/dependencies.log" >&2
    exit 1
fi
ffmpeg_root="$root/.deps/ffmpeg-host/root"
gtest=$(bash tools/setup-test-dependencies.sh | tail -1)

# ---- libcurl, which the released app uses for every request. Plain HTTP is enough here. ----
curl_version=8.18.0
curl_hash=40df79166e74aa20149365e11ee4c798a46ad57c34e4f68fd13100e2c9a91946
curl_root="$root/.deps/curl-host"
if [[ ! -f $curl_root/.complete || $(<"$curl_root/.complete") != "$curl_version" ]]; then
    archive="$root/.deps/curl-$curl_version.tar.xz"
    if [[ ! -f $archive ]]; then
        curl --fail --silent --show-error --location --max-time 120 \
            "https://curl.se/download/curl-$curl_version.tar.xz" -o "$archive.download"
        printf '%s  %s\n' "$curl_hash" "$archive.download" | sha256sum --check --strict >/dev/null
        mv "$archive.download" "$archive"
    fi
    printf '%s  %s\n' "$curl_hash" "$archive" | sha256sum --check --strict >/dev/null
    rm -rf -- "$curl_root"
    mkdir -p "$curl_root/source"
    tar -xJf "$archive" -C "$curl_root/source" --strip-components=1
    if ! { cmake -S "$curl_root/source" -B "$curl_root/build" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DBUILD_STATIC_LIBS=ON \
        -DCMAKE_INSTALL_PREFIX="$curl_root/root" -DCMAKE_INSTALL_LIBDIR=lib \
        -DBUILD_CURL_EXE=OFF -DBUILD_TESTING=OFF -DBUILD_LIBCURL_DOCS=OFF \
        -DBUILD_MISC_DOCS=OFF -DENABLE_CURL_MANUAL=OFF -DHTTP_ONLY=ON \
        -DCURL_ENABLE_SSL=OFF -DCURL_USE_LIBPSL=OFF -DCURL_ZSTD=OFF -DCURL_BROTLI=OFF \
        -DCURL_ZLIB=OFF -DUSE_NGHTTP2=OFF -DUSE_LIBIDN2=OFF -DCURL_USE_LIBSSH2=OFF &&
        cmake --build "$curl_root/build" --parallel "${BUILD_JOBS:-4}" &&
        cmake --install "$curl_root/build"; } > "$build/curl.log" 2>&1; then
        tail -60 "$build/curl.log" >&2
        exit 1
    fi
    rm -rf -- "$curl_root/source" "$curl_root/build"
    printf '%s\n' "$curl_version" > "$curl_root/.complete"
fi

bash tests/player/make-fixtures.sh "$fixtures"
python3 tests/player/patch_player_tree.py "$root" "$tree" > "$build/tree.log"

# ---- build ----
cache=$(command -v ccache || true)
sanitize="-O1 -g -ffile-prefix-map=$root=. -fsanitize=address,undefined -fno-omit-frame-pointer"
includes="-I$tree/src -I$tree/include -I$ffmpeg_root/include -I$curl_root/root/include"
strict='-Wall -Wextra -Wpedantic -Werror'
{
    echo "builddir = $build"
    echo "rule cxx"
    echo "  command = $cache ${HOST_CXX:-clang++} -std=c++20 -pthread $sanitize \$flags $includes -MD -MF \$out.d -c \$in -o \$out"
    echo "  depfile = \$out.d"
    echo "  deps = gcc"
    echo "rule cc"
    echo "  command = $cache ${HOST_CC:-clang} -std=gnu11 -pthread $sanitize \$flags $includes -MD -MF \$out.d -c \$in -o \$out"
    echo "  depfile = \$out.d"
    echo "  deps = gcc"
    echo "rule link"
    echo "  command = ${HOST_CXX:-clang++} -pthread $sanitize \$in -Wl,--wrap=clock_gettime \$libraries -o \$out"
    objects=()
    edge() {
        local rule=cxx object
        [[ $1 != *.c ]] || rule=cc
        object="$build/obj/$(basename "$1").o"
        echo "build $object: $rule $1"
        echo "  flags = $2"
        objects+=("$object")
    }
    for name in player media stream subtitles fields audio_tempo hls timeshift webm origin catalog color; do
        edge "$tree/src/iptv_$name.cpp" '-Wall -Wextra'
    done
    # The console's branch: every request through the released app's libcurl code.
    edge "$tree/src/iptv_http.cpp" '-Wall -Wextra -D__PROSPERO__'
    edge "$tree/src/tv_http_curl.cpp" '-Wall -Wextra'
    for name in native_backend vp9_packet audio_decode audio_normalize; do
        edge "$tree/src/iptv_$name.c" '-Wall -Wextra'
    done
    for source in "$root"/tests/player/*.cpp; do
        edge "$source" "$strict -isystem $gtest/googletest/include"
    done
    edge "$gtest/googletest/src/gtest-all.cc" "-isystem $gtest/googletest/include -I$gtest/googletest"
    edge "$gtest/googletest/src/gtest_main.cc" "-isystem $gtest/googletest/include -I$gtest/googletest"
    libraries=
    for name in avfilter avformat avcodec swresample avutil; do
        libraries+=" $ffmpeg_root/lib/lib$name.a"
    done
    echo "build $build/player_tests: link ${objects[*]}"
    echo "  libraries = $libraries $curl_root/root/lib/libcurl.a -lssl -lcrypto -lm"
    echo "default $build/player_tests"
} > "$build/build.ninja"
if ! ninja -j "${BUILD_JOBS:-4}" -f "$build/build.ninja" > "$build/build.log" 2>&1; then
    grep -E 'error|FAILED|undefined' -A12 "$build/build.log" | head -150 >&2
    exit 1
fi
[[ ${PLAYER_TEST_NO_RUN:-0} == 0 ]] || exit 0

export ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1
if (($#)); then
    exec "$build/player_tests" "$@"
fi
# The tests mostly wait for the clock, so the whole suite runs in a few processes at once.
shards=${PLAYER_TEST_SHARDS:-4}
workers=()
for ((shard = 0; shard < shards; ++shard)); do
    GTEST_TOTAL_SHARDS=$shards GTEST_SHARD_INDEX=$shard \
        "$build/player_tests" > "$build/shard-$shard.log" 2>&1 &
    workers+=($!)
done
status=0
for ((shard = 0; shard < shards; ++shard)); do
    wait "${workers[shard]}" || status=1
    cat "$build/shard-$shard.log"
done
exit "$status"
