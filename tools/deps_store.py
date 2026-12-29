#!/usr/bin/env python3
# ProsperoTV - One copy of the finished dependencies for every checkout and build tree.
# Copyright (C) 2026 ThatGuyKalvin
# SPDX-License-Identifier: GPL-3.0-or-later
"""usage: deps_store.py link [--root TREE] NAME...
       deps_store.py list
       deps_store.py prune [--days N] [--dry-run]

PROSPEROTV_DEPS names the store, a folder that outlives the checkouts. Without
it nothing is shared: `link` only removes links into a store, and the setup
scripts build into each tree's own .deps. The dev container sets it.

link   Puts each NAME where the setup scripts of TREE (default: this checkout)
       expect it, building it first when no tree on this machine has. Every
       setup script begins with this, so that it finds its own stamps and has
       nothing left to do, and never writes through a link that is out of date.
       A folder the tree already has is left to the script.
list   What the store holds, how large it is and who uses it.
prune  Removes entries no tree uses and no build asked for in N days (7).

An entry is the setup script's own result. The script runs in a folder that
holds only the files its recipe lists, so what is not in the entry's key cannot
have shaped it. The finished files then move to entries/NAME-KEY in one rename.
An entry somebody wrote to is built again and replaced. Two folder names of one
length make the move safe: a path of the build folder recorded in a library or
a .pc file is replaced by the entry's without shifting a byte.
"""
import argparse
from fnmatch import fnmatchcase
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import time
from typing import NamedTuple

try:
    import fcntl
except ImportError:  # Windows: the work is done in the container there
    fcntl = None

FORMAT = 1  # part of every key: raise it when entries are made differently
META = ".deps-store.json"
MARKER = ".deps-store-key"  # in a copy: the entry it was made from
KEY = re.compile(r"[a-z0-9-]+-[0-9a-f]{24}")
ENTRY_LINK = re.compile(rf"/entries/{KEY.pattern}/")

LINK = "link"
COPY = "copy"  # for what a build writes into, or replaces in place


class Recipe(NamedTuple):
    command: str
    inputs: tuple  # every file of the tree the command reads
    paths: dict  # what it makes (patterns from the tree's root), and how a tree gets it
    needs: tuple = ()
    probes: tuple = ()  # commands whose output (a compiler's version) is part of the key
    drop: tuple = ()  # build folders and archives nobody reads again
    only: dict = {}  # source folders, reduced to these names


HOST = ("gcc --version", '"${CC:-cc}" --version', '"${CXX:-c++}" --version')
CONSOLE = ('"${PS5_CLANG:-clang-18}" --version', '"${AR:-llvm-ar-18}" --version')
SETUP_NATIVE = "tools/setup-native-dependencies.sh"
SETUP_FFMPEG = ("tools/setup-audio-dependencies.sh", "tools/patch-ffmpeg-hls.py",
                "tools/patch-ffmpeg-color.py")
KIT = ("opengl-ui/tools/fetch-kit.sh", "opengl-ui/tools/kit-text.patch")
TEXT = "opengl-ui/tools/setup-text-dependencies.sh"
CJK = "opengl-ui/tools/fetch-cjk-fonts.sh"

RECIPES = {
    # ---- for the PC, in a checkout ----
    "kit": Recipe(
        f"bash {KIT[0]}", KIT, {"opengl-ui/.deps/ps5-homebrew-ui": LINK}),
    "text-host": Recipe(
        f"bash {TEXT}", (TEXT,),
        {"opengl-ui/.deps/text-host": LINK, "opengl-ui/.deps/text-download": LINK},
        probes=HOST, drop=("opengl-ui/.deps/text-host/*-build",),
        only={"opengl-ui/.deps/text-host/harfbuzz-[0-9]*": ("COPYING",),
              "opengl-ui/.deps/text-host/fribidi-[0-9]*": ("COPYING",)}),
    "cjk-fonts": Recipe(
        f"bash {CJK}", (CJK,), {"opengl-ui/.deps/fonts/noto-cjk-*": LINK}),
    "baked-fonts": Recipe(
        "bash opengl-ui/tools/bake-fonts.sh",
        ("opengl-ui/tools/bake-fonts.sh", "opengl-ui/tools/cjk-ranges.py",
         "opengl-ui/tools/font-baker/bake_list.cpp", *KIT, TEXT, CJK),
        {"opengl-ui/build/fonts": COPY},  # bake-fonts.sh writes the licenses on every run
        needs=("kit", "text-host", "cjk-fonts"),
        probes=('"${HOST_CXX:-clang++}" --version',)),
    "googletest": Recipe(
        "bash tools/setup-test-dependencies.sh", ("tools/setup-test-dependencies.sh",),
        {".deps/test/googletest": LINK}),
    "expat-host": Recipe(
        "bash tools/setup-guide-dependencies.sh host", ("tools/setup-guide-dependencies.sh",),
        {".deps/expat/host": LINK}, probes=HOST),
    "curl-host": Recipe(
        "bash tools/setup-curl-host.sh", ("tools/setup-curl-host.sh",),
        {".deps/curl-host": LINK}, probes=(*HOST, "pkg-config --modversion openssl")),
    "ffmpeg-host": Recipe(
        f"bash {SETUP_FFMPEG[0]} host", SETUP_FFMPEG, {".deps/ffmpeg-host": LINK},
        probes=(*HOST, "pkg-config --modversion openssl"), drop=(".deps/ffmpeg-host/build",)),
    # ---- for the console, in the build tree of opengl-ui/ps5/assemble.sh ----
    "native": Recipe(
        f"bash {SETUP_NATIVE}", (SETUP_NATIVE,), {".deps/native": LINK},
        probes=("clang-18 --version || clang --version", "llvm-ar-18 --version"),
        drop=(".deps/native/*.zip", ".deps/native/zlib/zlib-*", ".deps/native/zlib/build.log")),
    "pacbrew": Recipe(
        "bash tools/setup-pacbrew-dependencies.sh --all",
        ("tools/setup-pacbrew-dependencies.sh",), {".deps/pacbrew/v*": LINK}),
    "curl-ps5": Recipe(
        "bash tools/setup-curl-ps5.sh",
        ("tools/setup-curl-ps5.sh", SETUP_NATIVE, "tools/setup-pacbrew-dependencies.sh"),
        {".deps/http-ps5/root": LINK}, needs=("native", "pacbrew"), probes=CONSOLE),
    "ps5-opengl": Recipe(
        "bash tools/fetch-opengl-sdk.sh", ("tools/fetch-opengl-sdk.sh",),
        {".deps/ps5-opengl/ps5-opengl-sdk-*": LINK}, drop=(".deps/ps5-opengl/*.tar.gz",)),
    "ffmpeg-ps5": Recipe(
        f"bash {SETUP_FFMPEG[0]} ps5",
        (*SETUP_FFMPEG, "tools/setup-pacbrew-dependencies.sh"), {".deps/ffmpeg-audio": LINK},
        needs=("native", "pacbrew"), probes=(*HOST, *CONSOLE),
        drop=(".deps/ffmpeg-audio/build",)),
    "expat-ps5": Recipe(
        "bash tools/setup-guide-dependencies.sh ps5", ("tools/setup-guide-dependencies.sh",),
        {".deps/expat/ps5": LINK}, needs=("native",), probes=CONSOLE),
    "text-ps5": Recipe(
        "bash tools/setup-native-text.sh",
        ("tools/setup-native-text.sh", SETUP_NATIVE, "tooling/prospero-clang18"),
        {".deps/text-native": LINK}, needs=("native",), probes=CONSOLE,
        drop=(".deps/text-native/harfbuzz.o",),
        only={".deps/text-native/harfbuzz-*[0-9]": ("COPYING",)}),
    "lapy": Recipe(
        "python3 -B -c \"import runpy; made = runpy.run_path('tools/build-lapy-helper.py'); "
        "[made[step]() for step in ('fetch_lapy', 'fetch_sdk', 'fetch_ps5log')]\"",
        ("tools/build-lapy-helper.py",),
        # The helper is built inside its checkout, and its identity covers where ps5log.h is.
        {".deps/lapy/PS5-Lapy-JB-Daemon-*": COPY, ".deps/lapy/ps5log-*": COPY,
         ".deps/lapy/ps5-payload-sdk-*": LINK},
        drop=(".deps/lapy/*.zip",)),
}

# What else decides a compiler's output, and what must not reach a build that is for every tree.
KEY_VARIABLES = ("CC", "CXX", "CPP", "AR", "RANLIB", "LD", "CFLAGS", "CXXFLAGS", "CPPFLAGS",
                 "LDFLAGS", "CPATH", "LIBRARY_PATH", "PKG_CONFIG_PATH", "PKG_CONFIG_LIBDIR",
                 "PS5_CLANG", "LLVM_CONFIG")
PRIVATE_VARIABLES = ("KIT", "TV", "PROSPEROTV_DEPS", "CCACHE_BASEDIR", "CCACHE_NOHASHDIR",
                     "DESTDIR", "PREFIX", "MAKEFLAGS", "MFLAGS", "MAKELEVEL", "C_INCLUDE_PATH",
                     "CPLUS_INCLUDE_PATH", "OBJC_INCLUDE_PATH", "PKG_CONFIG_SYSROOT_DIR")


class StoreError(Exception):
    pass


def say(text):
    print(f"==> [deps] {text}", file=sys.stderr, flush=True)


def is_store_link(path):
    return path.is_symlink() and ENTRY_LINK.search(os.readlink(path)) is not None


def matching(root, pattern):
    """The paths of a pattern, dangling links too. Only its last part has wildcards."""
    folder, name = os.path.split(os.path.join(root, pattern))
    if not os.path.isdir(folder):
        return []
    return [Path(folder, found) for found in sorted(os.listdir(folder)) if fnmatchcase(found, name)]


def remove(path):
    if path.is_symlink() or path.is_file():
        path.unlink()
    elif path.exists():
        shutil.rmtree(path)


def replace_link(link, target):
    """Point `link` at `target` in one step, whoever else does the same."""
    link.parent.mkdir(parents=True, exist_ok=True)
    temporary = link.with_name(f".{link.name}.{os.getpid()}")
    remove(temporary)
    temporary.symlink_to(target)
    os.replace(temporary, link)


def lock(file, message=None, shared=False):
    """Lock an open file. Without a message a file that is in use gives False."""
    kind = fcntl.LOCK_SH if shared else fcntl.LOCK_EX
    try:
        fcntl.flock(file, kind | fcntl.LOCK_NB)
    except BlockingIOError:
        if message is None:
            return False
        say(message)
        fcntl.flock(file, kind)
    return True


def fingerprint(folder):
    """Names, sizes and times of an entry's files: fast, and shows whether anyone wrote to it."""
    lines = []
    for top, folders, names in os.walk(folder):
        in_git = os.path.basename(top) == ".git"
        for name in names + [name for name in folders if os.path.islink(os.path.join(top, name))]:
            path = os.path.join(top, name)
            relative = os.path.relpath(path, folder)
            # Looking at a checkout (git status) rewrites its index.
            if relative == META or (in_git and name == "index"):
                continue
            status = os.lstat(path)
            detail = os.readlink(path) if os.path.islink(path) else \
                f"{status.st_size} {status.st_mtime_ns}"
            lines.append(f"{relative}\0{detail}\n")
    return hashlib.sha256("".join(sorted(lines)).encode("utf-8", "surrogateescape")).hexdigest()


def relocate(folder, old, new):
    """Replace one path by another of the same length in every file and link of a folder."""
    old_bytes, new_bytes = os.fsencode(old), os.fsencode(new)
    if len(old_bytes) != len(new_bytes):
        raise StoreError(f"{old} and {new} differ in length")
    for top, folders, names in os.walk(folder):
        for name in names + folders:
            path = Path(top, name)
            if path.is_symlink():
                target = os.readlink(path)
                if str(old) in target:
                    path.unlink()
                    path.symlink_to(target.replace(str(old), str(new)))
            elif path.is_file():
                data = path.read_bytes()
                if old_bytes in data:
                    path.write_bytes(data.replace(old_bytes, new_bytes))


class Store:
    def __init__(self, folder, root):
        self.folder = Path(os.path.realpath(folder))
        self.root = Path(os.path.realpath(root))
        self.keys = {}
        self.probed = {}
        self.checked = set()  # entries found complete by this run
        for name in ("entries", "staging", "packing", "locks", "logs", "users"):
            (self.folder / name).mkdir(parents=True, exist_ok=True)
        self.everything = open(self.folder / "locks/store", "a", encoding="utf-8")
        # Some network filesystems cannot lock: find out before relying on it.
        lock(self.everything, "Waiting until the store is pruned", shared=True)

    def entry(self, key):
        return self.folder / "entries" / key

    def keys_in(self, part):
        return sorted(name for name in os.listdir(self.folder / part) if KEY.fullmatch(name))

    def meta(self, key):
        try:
            return json.loads((self.entry(key) / META).read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return None

    # ---- what an entry is made of ----

    def environment(self):
        return {name: value for name, value in os.environ.items()
                if name not in PRIVATE_VARIABLES and not name.startswith("CMAKE_")}

    def probe(self, command):
        if command not in self.probed:
            done = subprocess.run(["bash", "-c", command], env=self.environment(), text=True,
                                  stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                  stderr=subprocess.DEVNULL, check=False)
            # Clang names the folder it was called from: one compiler has several names.
            lines = [line for line in done.stdout.splitlines()
                     if not line.startswith("InstalledDir:")]
            self.probed[command] = [done.returncode, *lines]
        return self.probed[command]

    def key(self, name):
        if name not in self.keys:
            recipe = RECIPES[name]
            inputs = {}
            for relative in recipe.inputs:
                path = self.root / relative
                if not path.is_file():
                    raise StoreError(f"{name}: {path} is missing")
                inputs[relative] = hashlib.sha256(path.read_bytes()).hexdigest()
            system = [platform.system(), platform.machine()]
            if recipe.probes:
                try:
                    system.append(Path("/etc/os-release").read_text(encoding="utf-8"))
                except OSError:
                    system.append(platform.release())
            identity = {
                "format": FORMAT, "name": name, "recipe": recipe._asdict(), "inputs": inputs,
                "needs": [self.key(need) for need in recipe.needs], "system": system,
                "probes": [self.probe(command) for command in recipe.probes],
                "variables": {variable: os.environ[variable] for variable in KEY_VARIABLES
                              if recipe.probes and os.environ.get(variable)},
            }
            text = json.dumps(identity, sort_keys=True)
            self.keys[name] = f"{name}-{hashlib.sha256(text.encode()).hexdigest()[:24]}"
        return self.keys[name]

    # ---- making one ----

    def complete(self, key):
        if key in self.checked:
            return True
        meta = self.meta(key)
        if meta is None:
            return False
        if meta["fingerprint"] != fingerprint(self.entry(key)):
            say(f"{key} was changed after it was built; building it again")
            return False
        if not all(self.complete(need) for need in meta["needs"]):
            return False
        self.checked.add(key)
        return True

    def obtain(self, name):
        key = self.key(name)
        if self.complete(key):
            return key
        for need in RECIPES[name].needs:
            self.obtain(need)
        # The build inherits this file, so the lock outlives a killed parent until
        # the last of its children is gone: nobody else uses the same build folder.
        with open(self.folder / "locks" / key, "a", encoding="utf-8") as file:
            lock(file, f"Waiting for another build of {name}")
            if not self.complete(key):
                self.build(name, key, file.fileno())
        return key

    def build(self, name, key, lock_file):
        recipe = RECIPES[name]
        entry, staging, packing = (self.folder / part / key
                                   for part in ("entries", "staging", "packing"))
        say(f"Building {name} for every checkout on this machine")
        started = time.monotonic()
        remove(staging)  # what an interrupted build left
        remove(packing)
        for relative in recipe.inputs:
            (staging / relative).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(self.root / relative, staging / relative)
        needs = [self.key(need) for need in recipe.needs]
        for need in needs:
            for relative in self.meta(need)["paths"]:
                replace_link(staging / relative, self.entry(need) / relative)

        log = self.folder / "logs" / f"{key}.log"
        with open(log, "wb") as output:
            status = subprocess.run(["bash", "-euo", "pipefail", "-c", recipe.command],
                                    cwd=staging, env=self.environment(), stdin=subprocess.DEVNULL,
                                    stdout=output, stderr=output, pass_fds=(lock_file,),
                                    check=False).returncode
        if status != 0:
            tail = log.read_text(encoding="utf-8", errors="replace").splitlines()[-40:]
            print("\n".join(tail), file=sys.stderr)
            raise StoreError(f"{name} failed with status {status} ({log})")

        for pattern in recipe.drop:
            for path in matching(staging, pattern):
                remove(path)
        for pattern, names in recipe.only.items():
            for folder in matching(staging, pattern):
                for path in folder.iterdir():
                    if path.name not in names:
                        remove(path)
        paths = {}
        for pattern, mode in recipe.paths.items():
            made = [path for path in matching(staging, pattern) if not path.is_symlink()]
            if not made:
                raise StoreError(f"{name} did not make {pattern} ({log})")
            for path in made:
                relative = path.relative_to(staging).as_posix()
                (packing / relative).parent.mkdir(parents=True, exist_ok=True)
                path.rename(packing / relative)
                paths[relative] = mode
        relocate(packing, staging, entry)
        # Paths into a dependency that a library recorded lead somewhere here too.
        for need in needs:
            for relative in self.meta(need)["paths"]:
                replace_link(packing / relative, self.entry(need) / relative)
        meta = {"name": name, "paths": paths, "needs": needs, "fingerprint": fingerprint(packing)}
        (packing / META).write_text(json.dumps(meta, indent=1) + "\n", encoding="utf-8")
        # Until here others could read an entry somebody wrote to, and have it if this build fails.
        if entry.exists():
            entry.rename(staging / ".replaced")
        packing.rename(entry)
        remove(staging)
        say(f"{name} is ready ({time.monotonic() - started:.0f} s)")

    # ---- giving it to a tree ----

    def has_own(self, name):
        """The tree has this already, and not from a store: its setup script looks after it."""
        for pattern in RECIPES[name].paths:
            parent = (self.root / pattern).parent
            # snapshot-diff.sh links whole folders of another checkout.
            if not Path(os.path.realpath(parent)).is_relative_to(self.root):
                return True
            for path in matching(self.root, pattern):
                if not is_store_link(path) and not (path / MARKER).is_file():
                    return True
        return False

    def link(self, name):
        if self.has_own(name):
            return
        key = self.obtain(name)
        paths = self.meta(key)["paths"]
        for pattern in RECIPES[name].paths:
            for path in matching(self.root, pattern):  # other versions
                if is_store_link(path) and path.relative_to(self.root).as_posix() not in paths:
                    path.unlink()
        users = self.folder / "users" / key
        users.mkdir(exist_ok=True)
        for relative, mode in paths.items():
            source, path = self.entry(key) / relative, self.root / relative
            if mode == COPY:
                self.copy(source, path, key)
                continue
            if not path.is_symlink() or os.readlink(path) != str(source):
                replace_link(path, source)
            record = users / hashlib.sha256(os.fsencode(path)).hexdigest()[:24]
            if not record.is_symlink():
                replace_link(record, path)
        os.utime(users)

    def copy(self, source, path, key):
        marker = path / MARKER
        if marker.is_file() and marker.read_text(encoding="utf-8").strip() == key:
            return
        path.parent.mkdir(parents=True, exist_ok=True)
        temporary, old = (path.with_name(f".{path.name}.{os.getpid()}.{suffix}")
                          for suffix in ("new", "old"))
        remove(temporary)
        shutil.copytree(source, temporary, symlinks=True)
        (temporary / MARKER).write_text(key + "\n", encoding="utf-8")
        try:
            if path.exists():
                path.rename(old)
            temporary.rename(path)
        except OSError:  # another run in the same tree was faster
            if not marker.is_file():
                raise
        remove(temporary)
        remove(old)

    # ---- looking after the store ----

    def users(self, key):
        """The links that lead to an entry now."""
        folder = self.folder / "users" / key
        if not folder.is_dir():
            return []
        links = [Path(os.readlink(record)) for record in sorted(folder.iterdir())]
        inside = str(self.entry(key)) + "/"
        return [link for link in links if link.is_symlink() and os.readlink(link).startswith(inside)]

    def used(self):
        """Every entry a tree links to, and what those were built against."""
        waiting = [key for key in self.keys_in("entries") if self.users(key)]
        used = set()
        while waiting:
            key = waiting.pop()
            if key not in used:
                used.add(key)
                waiting += (self.meta(key) or {"needs": []})["needs"]
        return used

    def idle_days(self, key):
        try:
            last = (self.folder / "users" / key).stat().st_mtime
        except OSError:
            last = self.entry(key).stat().st_mtime
        return (time.time() - last) / 86400

    def list(self):
        used = self.used()
        total = 0
        for key in self.keys_in("entries"):
            size = sum(os.lstat(os.path.join(top, name)).st_blocks * 512
                       for top, _folders, names in os.walk(self.entry(key)) for name in names)
            total += size
            links = self.users(key)
            state = f"{len(links)} link(s)" if links else "in use by another entry" \
                if key in used else f"unused, last asked for {self.idle_days(key):.0f} days ago"
            print(f"{size / 1e6:7.0f} MB  {key}  {state}")
            for link in links:
                print(f"{'':12}{link}")
        print(f"{total / 1e6:7.0f} MB  {self.folder}")

    def prune(self, days, dry_run):
        if not dry_run and not lock(self.everything):
            raise StoreError("the store is in use; try again when the build is done")
        used = self.used()
        for key in self.keys_in("entries"):
            if key in used or self.idle_days(key) < days:
                continue
            print(f"{'would remove' if dry_run else 'removing'} {key}")
            if not dry_run:
                remove(self.entry(key) / META)  # first: half an entry must not look like one
                for path in (self.entry(key), self.folder / "users" / key,
                             self.folder / "logs" / f"{key}.log"):
                    remove(path)
        for key in () if dry_run else {*self.keys_in("staging"), *self.keys_in("packing")}:
            with open(self.folder / "locks" / key, "a", encoding="utf-8") as file:
                if lock(file):  # else children of a killed build are still at it
                    remove(self.folder / "staging" / key)
                    remove(self.folder / "packing" / key)


def detach(root, names):
    """No store: a link into one would let a setup script write there."""
    for name in names:
        for pattern in RECIPES[name].paths:
            for path in matching(root, pattern):
                if is_store_link(path):
                    say(f"PROSPEROTV_DEPS is not in use: {path} becomes this checkout's own")
                    path.unlink()


def open_store(root):
    folder = os.environ.get("PROSPEROTV_DEPS", "")
    if not folder:
        return None
    if not os.path.isabs(folder):
        raise StoreError(f"PROSPEROTV_DEPS must be an absolute path, not {folder}")
    if fcntl is None:
        say("no file locks on this system: building in the checkout")
        return None
    try:
        return Store(folder, root)
    except OSError as error:
        say(f"cannot use {folder} ({error}): building in the checkout")
        return None


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    link = commands.add_parser("link")
    link.add_argument("--root", default=Path(__file__).resolve().parents[1])
    link.add_argument("names", nargs="+", choices=list(RECIPES), metavar="NAME")
    commands.add_parser("list")
    prune = commands.add_parser("prune")
    prune.add_argument("--days", type=float, default=7)
    prune.add_argument("--dry-run", action="store_true")
    options = parser.parse_args(arguments)
    try:
        store = open_store(getattr(options, "root", "."))
        if options.command != "link":
            if store is None:
                raise StoreError("PROSPEROTV_DEPS names no store")
            if options.command == "list":
                store.list()
            else:
                store.prune(options.days, options.dry_run)
        elif store is None:
            detach(options.root, options.names)
        else:
            for name in options.names:
                store.link(name)
    except StoreError as error:
        print(f"deps_store: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
