# ProsperoTV - Let ccache find what another checkout on this computer already compiled.
# Copyright (C) 2026 ThatGuyKalvin
# SPDX-License-Identifier: GPL-3.0-or-later
#
# usage: source tools/share-ccache.sh <the checkout, or the app's build tree>
#
# ccache takes the paths below that folder as relative to where the compiler runs, and leaves that
# place itself out of what it compares. What the environment or ccache.conf sets already is kept.
# Run the compiler in that same folder, with -ffile-prefix-map=<folder>=. next to -g: then the
# names in traces and in __FILE__ are relative to it, not those of the checkout compiled first.

if command -v ccache >/dev/null; then
    ccache_settings=$(ccache --show-config)
    [[ $ccache_settings != *'(default) base_dir'* ]] || export CCACHE_BASEDIR=$1
    [[ $ccache_settings != *'(default) hash_dir'* ]] || export CCACHE_NOHASHDIR=1
    unset ccache_settings
fi
