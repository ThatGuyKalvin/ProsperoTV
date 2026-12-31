#!/usr/bin/env bash
# ProsperoTV - Build the interface for the PC and use it live in a web browser.
# Copyright (C) 2026 ThatGuyKalvin
# SPDX-License-Identifier: GPL-3.0-or-later
#
# usage: tools/host-live.sh [port] [options]     then open http://localhost:<port>/
#
#   port                  8780 when not given
#   --reset               forget the saved data first (sources, favorites, settings)
#   --empty               with new data: start without the demo sources, as a first launch
#   --data DIR            where the data is kept (default: opengl-ui/build/live-data)
#   --size WxH            the picture's size (default 1280x720)
#   --bind ADDRESS        the address to listen on (default 127.0.0.1; 0.0.0.0 inside a container)
#   --allow-host NAME     a name, besides localhost, that the page may be opened by
#   --no-video-preview    no moving test picture where a channel's live preview plays
#   --intro               play the opening when the first page connects
#   --large               55,000 more channels and 55,000 more movies in the demo playlist
#   --slow-sources        two more saved playlists; a search reaches the other sources 2 s apart
#   --art MODE            the demo's pictures: loaded (default), slow (2.5 s each), missing, or
#                         mixed (odd shapes, low resolutions, plates, missing and slow side by side)
#
# HOST_SANITIZE=1 runs it under AddressSanitizer and UBSan.
# KIT, TV, HOST_CXX, BUILD_JOBS as for tools/host-snapshots.sh.

set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
arguments=()
if [[ ${1:-} =~ ^[0-9]+$ ]]; then
    arguments=(--port "$1")
    shift
fi
for argument in "$@"; do
    if [[ $argument == -h || $argument == --help ]]; then
        sed -n '6,23p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
        exit 0
    fi
done

kit=$(bash "$root/tools/fetch-kit.sh")
tv=$(cd -- "${TV:-$root/..}" && pwd)
source "$root/../tools/share-ccache.sh" "$tv"
cxx=$(command -v "${HOST_CXX:-clang++}")
cache=$(command -v ccache || true)
expat=$(bash "$tv/tools/setup-guide-dependencies.sh" host | tail -1)
text=$(bash "$root/tools/setup-text-dependencies.sh")
sanitize=""
build="$root/build/live"
if [[ ${HOST_SANITIZE:-0} == 1 ]]; then
    sanitize="-fsanitize=address,undefined -fno-omit-frame-pointer -g -ffile-prefix-map=$tv=."
    build="$root/build/live-sanitize"
fi
mkdir -p "$build/obj"

includes="-I$root/src -I$root/host -I$kit/src -I$kit/third_party -I$tv/include -I$tv/vendor/qrcodegen -I$expat/include -I$text/include/harfbuzz -I$text/include/fribidi"
{
    echo "builddir = $build"
    echo "rule cxx"
    echo "  command = $cache $cxx -std=c++20 -O2 -Wall -Wextra $sanitize \$flags -DGL_GLEXT_PROTOTYPES=1 $includes -MD -MF \$out.d -c \$in -o \$out"
    echo "  depfile = \$out.d"
    echo "  deps = gcc"
    echo "  description = CXX \$in"
    echo "rule link"
    echo "  command = $cxx $sanitize \$in $expat/lib/libexpat.a $text/lib/libharfbuzz.a $text/lib/libfribidi.a -lpng -ljpeg -lz -lEGL -lGL -lsqlite3 -lssl -lcrypto -lpthread -lm -o \$out"
    echo "  description = LINK \$out"
    objects=()
    edge() {
        local source=$1 flags=$2
        local object="$build/obj/$(echo "${source#/}" | tr '/' '_').o"
        echo "build $object: cxx $source"
        echo "  flags = $flags"
        objects+=("$object")
    }
    # As in host-snapshots.sh: the console's exception-free app code, and one RTTI setting.
    for source in "$root"/src/tv/*.cpp "$root"/src/tv/widgets/*.cpp; do
        edge "$source" "-Werror -fno-exceptions"
    done
    for source in "$root"/host/live/*.cpp; do
        edge "$source" "-Werror"
    done
    for source in "$root"/host/host_platform.cpp "$root"/host/host_preview.cpp "$kit/host/platform_host.cpp"; do
        edge "$source" ""
    done
    while IFS= read -r relative; do
        [[ -n $relative ]] || continue
        edge "$kit/src/$relative" ""
    done < "$root/tools/kit-sources.txt"
    for name in iptv_catalog iptv_color iptv_http iptv_origin iptv_source_state iptv_store iptv_user_state iptv_xtream; do
        edge "$tv/src/$name.cpp" ""
    done
    echo "build $build/tv_live: link ${objects[*]}"
    echo "default $build/tv_live"
} > "$build/build.ninja"

echo "building the live preview..."
if ! (cd "$tv" && ninja -j "${BUILD_JOBS:-4}" -f "$build/build.ninja") > "$build/build.log" 2>&1; then
    grep -E 'error|FAILED' -A8 "$build/build.log" | head -150 >&2
    exit 1
fi
grep -E 'warning' -A5 "$build/build.log" | head -60 >&2 || true

fonts=$(bash "$root/tools/bake-fonts.sh")
playlist="$root/build/sample.m3u"
[[ -f $playlist ]] || python3 "$root/tools/make-sample-playlist.py" "$playlist"
# exec: Ctrl-C and a container's stop signal reach the program itself. The software GL driver
# keeps memory until exit; only the app's own errors count.
exec env ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
    EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe \
    "$build/tv_live" --fonts "$fonts" --playlist "$playlist" \
    --logo "$root/ps5/sce_sys/icon0.png" --page "$root/host/live/page" \
    --data "$root/build/live-data" ${arguments[@]+"${arguments[@]}"} "$@"
