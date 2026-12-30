#!/usr/bin/env bash
# ProsperoTV - Synthetic films and channels for the player tests; they stay in build/.
# Copyright (C) 2026 ThatGuyKalvin
# SPDX-License-Identifier: GPL-3.0-or-later
#
# usage: tests/player/make-fixtures.sh <folder>
#
# 25 pictures a second everywhere, B-frames, and two sound tracks told apart by their channels:
# English is mono and Spanish is stereo.
set -euo pipefail
output=$1
stamp=$(sha256sum "${BASH_SOURCE[0]}" | cut -d ' ' -f1)
if [[ -f $output/.complete && $(<"$output/.complete") == "$stamp" ]]; then
    exit 0
fi
rm -rf -- "$output"
mkdir -p "$output/hls"
cd "$output"

make() { ffmpeg -hide_banner -loglevel error -nostdin -y "$@"; }
# encode <seconds> <size> <keyframe distance> <quality> <output and its options>
encode() {
    local seconds=$1 size=$2 distance=$3 quality=$4
    shift 4
    make -f lavfi -i "testsrc2=size=$size:rate=25" -f lavfi -i sine=frequency=440:sample_rate=48000 \
        -f lavfi -i sine=frequency=880:sample_rate=48000 -t "$seconds" -map 0:v -map 1:a -map 2:a \
        -c:v libx264 -preset veryfast -threads 2 -profile:v high -pix_fmt yuv420p -crf "$quality" \
        -bf 2 -g "$distance" -keyint_min "$distance" -sc_threshold 0 \
        -c:a aac -b:a 64k -ac:a:0 1 -ac:a:1 2 \
        -metadata:s:a:0 language=eng -metadata:s:a:1 language=spa "$@"
}
encode 20 320x180 25 12 -movflags +faststart film.mp4
mkdir -p dash dash-long dash-parts dash-frames
make -i film.mp4 -t 6 -map 0:v -map 0:a:0 -c copy -f dash -seg_duration 1 \
    -use_timeline 1 -use_template 1 dash/index.mpd
make -i film.mp4 -t 18 -map 0:v -map 0:a:0 -c copy -f dash -seg_duration 6 \
    -use_timeline 1 -use_template 1 dash-long/index.mpd
make -i film.mp4 -t 12 -map 0:v -map 0:a -c copy -f dash -seg_duration 6 \
    -frag_type duration -frag_duration 0.5 -use_timeline 1 -use_template 1 \
    -adaptation_sets 'id=0,streams=v id=1,streams=1 id=2,streams=2' dash-parts/index.mpd
make -i film.mp4 -t 6 -map 0:v -map 0:a:0 -c copy -f dash -seg_duration 6 \
    -streaming 1 -use_timeline 1 -use_template 1 dash-frames/index.mpd
make -i film.mp4 -map 0 -c copy film.mkv
encode 20 320x180 100 20 -movflags +faststart sparse.mp4 # a keyframe every four seconds
encode 90 320x180 25 24 -f mpegts live.ts
for quality in high low; do
    size=320x180
    [[ $quality == high ]] || size=160x90
    encode 20 "$size" 25 20 film-$quality.mp4
    if [[ $quality == low ]]; then
        mkdir -p dash-ladder
        make -i film.mp4 -i film-low.mp4 -map 0:v -map 1:v -map 0:a -c copy -f dash \
            -adaptation_sets 'id=0,streams=v id=1,streams=2 id=2,streams=3' \
            -seg_duration 1 -use_timeline 1 -use_template 1 dash-ladder/index.mpd
    fi
    make -i film-$quality.mp4 -map 0:v -map 0:a:0 -c copy -hls_time 2 -hls_list_size 0 \
        -hls_segment_filename "hls/$quality-%02d.ts" "hls/$quality.m3u8"
    rm film-$quality.mp4
done
cat > hls/master.m3u8 <<'MASTER'
#EXTM3U
#EXT-X-STREAM-INF:BANDWIDTH=2000000,RESOLUTION=320x180,CODECS="avc1.64000d,mp4a.40.2"
high.m3u8
#EXT-X-STREAM-INF:BANDWIDTH=500000,RESOLUTION=160x90,CODECS="avc1.64000b,mp4a.40.2"
low.m3u8
MASTER
make -i live.ts -map 0:v -map 0:a:0 -c copy -hls_time 2 -hls_list_size 0 \
    -hls_segment_filename 'hls/live-%02d.ts' hls/live.m3u8
printf '%s\n' "$stamp" > .complete
