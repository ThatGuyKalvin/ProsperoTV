#!/usr/bin/env bash
# ProsperoTV - Show what a change does to the pictures of the interface.
# Copyright (C) 2026 ThatGuyKalvin
# SPDX-License-Identifier: GPL-3.0-or-later
#
# usage: tools/snapshot-diff.sh [base]
#
# Renders the walk (tools/host-snapshots.sh) for a base revision and for the
# checkout as it is, uncommitted changes included, and compares the pictures.
#
# base  a Git revision (default: where HEAD left origin/main), or a .tar file of
#       one (git archive), for a place without the repository
#
# The result, replaced on every run, is in build/snapshot-diff:
#   report/index.html, report/summary.md   what changed (tools/compare-snapshots.py)
#   before/, after/                        the pictures; before.log, after.log
#
# Exit status: 0 nothing changed, 1 pictures changed, 2 it could not be told.
#
# SNAPSHOT_GIT     the repository to take the base from (default: this checkout)
# HOST_CXX, BUILD_JOBS, TV_THEME, TV_LARGER_TEXT, TV_HIGH_CONTRAST,
# TV_LANGUAGE_OVERRIDE   as for host-snapshots.sh, for both revisions
#
# The base is drawn with this checkout's walk and stand-ins (host/), so only the
# interface differs. When those do not work with the base, it is drawn with its own.

set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
tv=$(cd -- "$root/.." && pwd)
repository=${SNAPSHOT_GIT:-$tv}
out="$root/build/snapshot-diff"
base=
compared=0
cleanup() {
    local status=$?
    [[ -z $base ]] || rm -rf -- "$base"
    # 1 means "pictures changed": only the comparison may say so.
    [[ $status == 0 || $compared == 1 ]] || exit 2
}
trap cleanup EXIT
fail() {
    echo "snapshot-diff: $1" >&2
    exit 2
}
[[ $# -le 1 ]] || fail "usage: tools/snapshot-diff.sh [base]"

# ---- the base's files, in a folder of their own ----
mkdir -p "$root/build" || fail "cannot write to $root/build"
# A short path: older revisions make one file name of each source's whole path.
base=$(mktemp -d "$root/build/base.XXXXXX") || fail "no temporary folder"
if [[ ${1:-} == *.tar ]]; then
    # git archive writes the commit into the file. Git 2.43 fails to read it in a folder with a
    # long path, hence the /.
    name=$( (cd / && git get-tar-commit-id) < "$1" 2>/dev/null | cut -c1-7) || true
    name=${name:-$(basename -- "$1")}
    tar -xf "$1" -C "$base" || fail "cannot unpack $1"
else
    if [[ -n ${1:-} ]]; then
        revision=$(git -C "$repository" rev-parse --verify --quiet "$1^{commit}") ||
            fail "no revision $1 in $repository"
    else
        revision=$(git -C "$repository" merge-base HEAD origin/main 2>/dev/null) ||
            fail "no common commit with origin/main in $repository: fetch it, or name a base"
    fi
    name=$(git -C "$repository" log -1 --format='%h (%s)' "$revision")
    git -C "$repository" archive "$revision" | tar -xf - -C "$base" ||
        fail "cannot read $revision"
fi
[[ -f $base/opengl-ui/tools/host-snapshots.sh ]] || fail "$name has no walk to render"
echo "before: $name"
echo "after:  this checkout"

rm -rf -- "$out"
mkdir -p "$out"

# ---- the checkout ----
bash "$root/tools/host-snapshots.sh" "$out/after" > "$out/after.log" 2>&1 || {
    tail -40 "$out/after.log" >&2
    fail "this checkout did not render ($out/after.log)"
}

# ---- the base ----
# A dependency is shared when the scripts that pin and build it are the same in both. Whether they
# ask the store for it first (tools/deps_store.py) makes no difference to what it is.
share() {
    local folder=$1 script
    shift
    for script in "$@"; do
        cmp -s <(grep -v deps_store "$tv/$script") <(grep -v deps_store "$base/$script") || return 0
    done
    [[ -d $tv/$folder ]] || return 0
    mkdir -p "$(dirname -- "$base/$folder")"
    ln -s "$tv/$folder" "$base/$folder"
}
# Expat's stamp is of the whole script: another one would build it again, in this checkout's folder.
expat=tools/setup-guide-dependencies.sh
! cmp -s "$tv/$expat" "$base/$expat" || share .deps/expat "$expat"
share opengl-ui/.deps/ps5-homebrew-ui opengl-ui/tools/fetch-kit.sh opengl-ui/tools/kit-text.patch
share opengl-ui/.deps/text-download opengl-ui/tools/setup-text-dependencies.sh
share opengl-ui/.deps/text-host opengl-ui/tools/setup-text-dependencies.sh
share opengl-ui/.deps/fonts opengl-ui/tools/fetch-cjk-fonts.sh
# The baked fonts are a copy: their stamp says whether the base bakes others.
mkdir -p "$base/opengl-ui/build"
cp -a "$root/build/fonts" "$base/opengl-ui/build/fonts"

draw_base() {
    rm -rf -- "$out/before"
    # The same channels for both, newer than the script that would make others.
    cp "$root/build/sample.m3u" "$base/opengl-ui/build/sample.m3u"
    env -u TV CCACHE_BASEDIR="${CCACHE_BASEDIR:-$base}" bash "$base/opengl-ui/tools/host-snapshots.sh" \
        "$out/before" > "$out/before.log" 2>&1
}
note="Before: $name. After: the checkout."
mv "$base/opengl-ui/host" "$base/own-host"
cp -a "$root/host" "$base/opengl-ui/host"
if ! draw_base; then
    echo "the base does not work with this checkout's walk: drawing it with its own" >&2
    mv "$out/before.log" "$out/before-shared-walk.log"
    # Its files are older than the objects just made from the other walk: start over.
    rm -rf -- "$base/opengl-ui/host" "$base/opengl-ui/build/host"
    mv "$base/own-host" "$base/opengl-ui/host"
    note+=" The two were drawn by different walks (opengl-ui/host), which can also be a difference."
    drawn=1
    draw_base || drawn=0
    if [[ ! -f $base/opengl-ui/host/walk_clock.hpp ]]; then
        # Older walks run in real time, and crash after most of the pictures.
        note+=" The base's walk is from before its time was simulated: moments differ, some are missing."
        [[ -z $(compgen -G "$out/before/[0-9]*.png") ]] || drawn=1
    fi
    if [[ $drawn == 0 ]]; then
        tail -40 "$out/before.log" >&2
        fail "the base did not render ($out/before.log)"
    fi
    echo "$note" >&2
fi

compared=1
python3 "$root/tools/compare-snapshots.py" "$out/before" "$out/after" "$out/report" --note "$note"
