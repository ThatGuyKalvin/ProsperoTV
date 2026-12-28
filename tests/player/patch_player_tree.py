#!/usr/bin/env python3
# ProsperoTV - The player's sources as the released build compiles them, for the PC tests.
# Copyright (C) 2026 ThatGuyKalvin
# SPDX-License-Identifier: GPL-3.0-or-later
"""usage: patch_player_tree.py <repository> <output tree>

The released app does not compile src/ as it is: opengl-ui/ps5/patch_tree.py edits copies of the
player, its decoder backend and its HTTP code first. The tests build the same edited copies. Only
the edits of tools/build.sh are left out: that file comes from the UI kit, which is not fetched.
Files keep their old modification time when their content did not change.
"""
import shutil
import sys
import tempfile
from pathlib import Path

root, output = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
patcher = root / "opengl-ui/ps5/patch_tree.py"
source = patcher.read_text(encoding="utf-8")
hook = "def swap(path, old, new, count=1):\n"
if source.count(hook) != 1:
    sys.exit("patch_tree.py no longer defines swap() as expected; update patch_player_tree.py")
source = source.replace(hook, hook + "    if path == 'tools/build.sh':\n        return\n")

with tempfile.TemporaryDirectory() as directory:
    tree = Path(directory) / "tree"
    (tree / "src").mkdir(parents=True)
    # What ps5/assemble.sh copies, without the kit, the interface and the assets.
    for file in sorted((root / "src").glob("iptv_*")):
        if file.name != "iptv_app.cpp":
            shutil.copy(file, tree / "src")
    shutil.copytree(root / "include", tree / "include", ignore=shutil.ignore_patterns("iptv_app.h"))
    shutil.copytree(root / "vendor/minimp3", tree / "vendor/minimp3")
    shutil.copytree(root / "opengl-ui/ps5/src", tree / "src", dirs_exist_ok=True)
    (tree / "sce_sys").mkdir()
    shutil.copy(root / "sce_sys/param.json", tree / "sce_sys")
    sys.argv = [str(patcher), str(tree)]
    exec(compile(source, str(patcher), "exec"), {"__name__": "__main__", "__file__": str(patcher)})

    wanted = {file.relative_to(tree) for file in tree.rglob("*") if file.is_file()}
    if output.exists():
        for file in list(output.rglob("*")):
            if file.is_file() and file.relative_to(output) not in wanted:
                file.unlink()
    for name in sorted(wanted):
        target, content = output / name, (tree / name).read_bytes()
        if not target.is_file() or target.read_bytes() != content:
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(content)
