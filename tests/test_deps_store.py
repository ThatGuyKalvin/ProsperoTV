#!/usr/bin/env python3
# ProsperoTV - The shared store of finished dependencies, with fake ones and no network.
# Copyright (C) 2026 ThatGuyKalvin
# SPDX-License-Identifier: GPL-3.0-or-later

import fcntl
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest


ROOT = Path(__file__).resolve().parents[1]

# Two dependencies like the real ones: a library that records its prefix, and one built with it.
SETUP_BASE = """set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
out="$root/.deps/base-1.0"
stamp=$(sha256sum "$0" | cut -d' ' -f1)
[[ ! -f $root/tools/deps_store.py ]] || python3 "$root/tools/deps_store.py" link base
[[ ! -f $out/.complete || $(<"$out/.complete") != "$stamp" ]] || exit 0
mkdir -p "$out/lib" "$out/work"
echo built >> "$LOG/base"
printf 'prefix=%s\\n' "$out" > "$out/lib/base.pc"
printf '\\0binary %s/lib\\0tail' "$out" > "$out/lib/base.a"
ln -s "$out/lib/base.a" "$out/lib/absolute"
: > "$out/half-done"
if [[ -n ${PAUSE:-} ]]; then
    echo $$ > "$LOG/builder"
    while [[ -e $PAUSE ]]; do sleep 0.02; done
fi
[[ -z ${FAIL:-} ]] || { echo 'the compiler said no'; exit 3; }
rm "$out/half-done"
echo "$stamp" > "$out/.complete"
"""
SETUP_TOP = """set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
out="$root/build/top"
mkdir -p "$out"
[[ ! -f $out/top.txt ]] || exit 0
echo built >> "$LOG/top"
cat "$root/.deps/base-1.0/lib/base.pc" > "$out/top.txt"
"""
DRIVER = """import sys
sys.dont_write_bytecode = True
sys.path.insert(0, {tools!r})
import deps_store as store
store.__file__ = __file__
store.RECIPES = {{
    "base": store.Recipe("bash tools/setup-base.sh", ("tools/setup-base.sh",),
                         {{".deps/base-*": store.LINK}}, probes=("cat $LOG/compiler",),
                         drop=(".deps/base-1.0/work",)),
    "top": store.Recipe("bash tools/setup-top.sh", ("tools/setup-top.sh",),
                        {{"build/top": store.COPY}}, needs=("base",)),
    "greedy": store.Recipe("cat tools/setup-top.sh", ("tools/setup-base.sh",),
                           {{".deps/greedy": store.LINK}}),
}}
sys.exit(store.main())
"""


class DepsStoreTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.folder = Path(os.path.realpath(temporary.name))
        self.store = self.folder / "store"
        self.log = self.folder / "log"
        self.log.mkdir()
        (self.log / "compiler").write_text("clang 18\n")
        self.driver = self.folder / "driver.py"
        self.driver.write_text(DRIVER.format(tools=str(ROOT / "tools")))
        self.one = self.tree("one")
        self.two = self.tree("two")

    def tree(self, name):
        tree = self.folder / name
        (tree / "tools").mkdir(parents=True)
        (tree / "tools/setup-base.sh").write_text(SETUP_BASE)
        (tree / "tools/setup-top.sh").write_text(SETUP_TOP)
        return tree

    def environment(self, **extra):
        environment = {**os.environ, "LOG": str(self.log), "PROSPEROTV_DEPS": str(self.store)}
        for name in ("KIT", "FAIL", "PAUSE"):
            environment.pop(name, None)
        return {**environment, **{name: str(value) for name, value in extra.items()}}

    def start(self, *arguments, **extra):
        return subprocess.Popen([sys.executable, str(self.driver), *map(str, arguments)],
                                env=self.environment(**extra), text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    def finish(self, process, status=0):
        output, errors = process.communicate(timeout=60)
        self.assertEqual(process.returncode, status, errors)
        return output, errors

    def link(self, tree, *names, status=0, **extra):
        return self.finish(self.start("link", "--root", tree, *names, **extra), status)

    def setup(self, tree, script="setup-base.sh", **extra):
        subprocess.run(["bash", str(tree / "tools" / script)], env=self.environment(**extra),
                       capture_output=True, check=True)

    def checkouts(self):
        """The two trees, with a tools/deps_store.py for their setup scripts to call."""
        for tree in (self.one, self.two):
            shutil.copy(self.driver, tree / "tools/deps_store.py")
            self.setup(tree)
        self.assertEqual(self.builds(), 1)
        return Path(os.readlink(self.one / ".deps/base-1.0"))

    def builds(self, name="base"):
        file = self.log / name
        return len(file.read_text().splitlines()) if file.exists() else 0

    def entries(self):
        folder = self.store / "entries"
        return sorted(path.name for path in folder.iterdir()) if folder.exists() else []

    def wait_for(self, condition):
        deadline = time.monotonic() + 30
        while not condition():
            self.assertLess(time.monotonic(), deadline, "timed out")
            time.sleep(0.02)

    def test_second_tree_reuses_the_entry_and_the_script_has_nothing_to_do(self):
        self.link(self.one, "base")
        self.link(self.two, "base")
        self.setup(self.one)
        self.setup(self.two)
        self.assertEqual(self.builds(), 1)
        links = [os.readlink(tree / ".deps/base-1.0") for tree in (self.one, self.two)]
        self.assertEqual(links[0], links[1])
        self.assertFalse((self.one / ".deps/base-1.0/work").exists())
        self.assertEqual(list((self.store / "staging").iterdir()), [])
        self.assertEqual(list((self.store / "packing").iterdir()), [])

    def test_recorded_paths_lead_into_the_entry(self):
        self.link(self.one, "base")
        entry = Path(os.readlink(self.one / ".deps/base-1.0"))
        self.assertEqual((entry / "lib/base.pc").read_text(), f"prefix={entry}\n")
        self.assertEqual((entry / "lib/base.a").read_bytes(),
                         b"\0binary " + os.fsencode(entry) + b"/lib\0tail")
        self.assertEqual(os.readlink(entry / "lib/absolute"), str(entry / "lib/base.a"))

    def test_without_the_variable_nothing_is_shared(self):
        for value in ("", None):
            environment = self.environment()
            environment.pop("PROSPEROTV_DEPS")
            if value is not None:
                environment["PROSPEROTV_DEPS"] = value
            done = subprocess.run([sys.executable, str(self.driver), "link", "--root",
                                   str(self.one), "base", "top"], env=environment, text=True,
                                  capture_output=True, check=True)
            self.assertEqual((done.stdout, done.stderr), ("", ""))
        self.assertFalse(self.store.exists())
        self.assertEqual([path.name for path in self.one.iterdir()], ["tools"])

    def test_a_tree_that_stops_using_the_store_cannot_write_to_it(self):
        self.link(self.one, "base")
        shutil.rmtree(self.store / "entries")  # a dangling link must go too
        self.link(self.two, "base")
        for tree in (self.one, self.two):
            self.link(tree, "base", PROSPEROTV_DEPS="")
            self.assertFalse((tree / ".deps/base-1.0").is_symlink())
            (tree / "tools/setup-base.sh").write_text(SETUP_BASE + "# another version\n")
            self.setup(tree)
            self.assertTrue((tree / ".deps/base-1.0/.complete").is_file())
        self.assertEqual(len(self.entries()), 1)
        self.link(self.tree("three"), "base")
        self.assertEqual(self.builds(), 4)  # two shared, two of the trees' own

    def test_a_setup_script_run_alone_leaves_the_entry_of_others(self):
        entry = self.checkouts()
        before = (entry / ".complete").read_text()
        (self.two / "tools/setup-base.sh").write_text(SETUP_BASE + "# another version\n")
        self.setup(self.two)
        self.assertNotEqual((self.two / ".deps/base-1.0/.complete").read_text(), before)
        self.assertEqual((self.one / ".deps/base-1.0/.complete").read_text(), before)
        self.setup(self.one)
        self.assertEqual((self.builds(), len(self.entries())), (2, 2))

    def test_a_setup_script_run_alone_mends_a_dangling_link(self):
        entry = self.checkouts()
        shutil.rmtree(entry.parents[1])
        self.setup(self.one)
        self.assertTrue((entry / ".complete").is_file())
        shutil.rmtree(self.store)
        self.setup(self.one)
        self.assertTrue((entry / ".complete").is_file())

    def test_a_setup_script_run_alone_without_the_variable_builds_in_its_tree(self):
        entry = self.checkouts()
        self.setup(self.one, PROSPEROTV_DEPS="")
        self.assertFalse((self.one / ".deps/base-1.0").is_symlink())
        self.assertTrue((self.one / ".deps/base-1.0/.complete").is_file())
        self.assertEqual(self.builds(), 2)
        self.setup(self.two)
        self.assertEqual(self.builds(), 2)  # the entry is as it was
        self.assertEqual(os.readlink(self.two / ".deps/base-1.0"), str(entry))

    def test_a_folder_the_tree_has_is_kept(self):
        self.setup(self.one)
        self.link(self.one, "base")
        self.assertFalse((self.one / ".deps/base-1.0").is_symlink())
        self.assertEqual(self.entries(), [])

    def test_a_folder_linked_from_another_checkout_is_left_alone(self):
        self.link(self.one, "base")
        (self.two / ".deps").symlink_to(self.one / ".deps")
        before = os.readlink(self.one / ".deps/base-1.0")
        (self.two / "tools/setup-base.sh").write_text(SETUP_BASE + "# another version\n")
        self.link(self.two, "base")
        self.assertEqual(os.readlink(self.one / ".deps/base-1.0"), before)

    def test_a_changed_script_or_compiler_makes_another_entry(self):
        self.link(self.one, "base")
        self.link(self.two, "base")
        first = os.readlink(self.one / ".deps/base-1.0")
        (self.two / "tools/setup-base.sh").write_text(SETUP_BASE + "# another version\n")
        self.link(self.two, "base")
        self.setup(self.two)
        self.setup(self.one)
        self.assertEqual(self.builds(), 2)
        self.assertEqual(os.readlink(self.one / ".deps/base-1.0"), first)
        self.assertNotEqual(os.readlink(self.two / ".deps/base-1.0"), first)
        # The same compiler by another name is the same.
        (self.log / "compiler").write_text("clang 18\nInstalledDir: /elsewhere\n")
        self.link(self.one, "base")
        self.assertEqual(self.builds(), 2)
        (self.log / "compiler").write_text("clang 19\n")
        self.link(self.one, "base")
        self.assertEqual(len(self.entries()), 3)
        # And back again: the first entry is still there.
        (self.log / "compiler").write_text("clang 18\n")
        self.link(self.one, "base")
        self.assertEqual(os.readlink(self.one / ".deps/base-1.0"), first)
        self.assertEqual(self.builds(), 3)

    def test_a_copy_belongs_to_the_tree_and_follows_the_entry(self):
        self.link(self.one, "top")
        self.link(self.two, "top")
        self.assertEqual((self.builds("base"), self.builds("top")), (1, 1))
        copied = self.one / "build/top/top.txt"
        self.assertFalse((self.one / "build/top").is_symlink())
        copied.write_text("changed here")
        self.link(self.one, "top")
        self.assertEqual(copied.read_text(), "changed here")
        self.assertIn("prefix=", (self.two / "build/top/top.txt").read_text())
        # A dependency's change is a change.
        (self.one / "tools/setup-base.sh").write_text(SETUP_BASE + "# another version\n")
        self.link(self.one, "top")
        self.assertEqual(self.builds("top"), 2)
        self.assertIn("prefix=", copied.read_text())

    def test_builds_at_once_make_one_entry(self):
        trees = [self.one, self.two] + [self.tree(f"more-{index}") for index in range(4)]
        gate = self.folder / "gate"
        gate.touch()
        running = [self.start("link", "--root", tree, "top", PAUSE=gate) for tree in trees]
        self.wait_for((self.log / "builder").exists)
        time.sleep(0.3)
        gate.unlink()
        for process in running:
            self.finish(process)
        self.assertEqual((self.builds("base"), self.builds("top")), (1, 1))
        for tree in trees:
            self.assertTrue((tree / "build/top/top.txt").is_file())

    def test_a_killed_build_is_made_again_after_its_last_process_ended(self):
        gate = self.folder / "gate"
        gate.touch()
        killed = self.start("link", "--root", self.one, "base", PAUSE=gate)
        self.wait_for((self.log / "builder").exists)
        killed.kill()
        killed.wait()
        killed.stdout.close()
        killed.stderr.close()
        self.assertEqual(self.entries(), [])
        self.assertFalse((self.one / ".deps").exists())
        # The script outlives its parent and still writes to the build folder.
        waiting = self.start("link", "--root", self.two, "base")
        time.sleep(0.5)
        self.assertIsNone(waiting.poll())
        self.assertEqual(self.builds(), 1)
        os.kill(int((self.log / "builder").read_text()), signal.SIGKILL)
        self.finish(waiting)
        self.assertEqual(self.builds(), 2)
        self.assertFalse((self.two / ".deps/base-1.0/half-done").exists())
        self.setup(self.two)
        self.assertEqual(self.builds(), 2)

    def test_a_failed_build_says_why_and_leaves_no_entry(self):
        _output, errors = self.link(self.one, "base", status=1, FAIL=1)
        self.assertIn("the compiler said no", errors)
        self.assertEqual(self.entries(), [])
        self.link(self.one, "base")

    def test_a_file_the_recipe_does_not_list_is_not_there(self):
        _output, errors = self.link(self.one, "greedy", status=1)
        self.assertIn("setup-top.sh", errors)

    def test_an_entry_somebody_wrote_to_is_made_again(self):
        self.link(self.one, "base")
        entry = Path(os.readlink(self.one / ".deps/base-1.0"))
        original = (entry / "lib/base.a").read_bytes()
        for damage in (lambda: (entry / "lib/base.a").write_bytes(b"other"),
                       lambda: (entry / "lib/extra").write_bytes(b""),
                       lambda: (entry / "lib/base.pc").unlink()):
            damage()
            _output, errors = self.link(self.two, "base")
            self.assertIn("was changed", errors)
            self.assertEqual((entry / "lib/base.a").read_bytes(), original)
            self.assertFalse((entry / "lib/extra").exists())
        self.assertEqual(self.builds(), 4)

    def test_an_entry_can_be_read_until_the_new_one_is_ready(self):
        self.link(self.one, "base")
        library = self.one / ".deps/base-1.0/lib/base.a"
        original = library.read_bytes()
        extra = library.with_name("extra")
        extra.touch()
        self.link(self.two, "base", status=1, FAIL=1)
        self.assertEqual(library.read_bytes(), original)
        gate = self.folder / "gate"
        gate.touch()
        (self.log / "builder").unlink(missing_ok=True)
        building = self.start("link", "--root", self.two, "base", PAUSE=gate)
        self.wait_for((self.log / "builder").exists)
        self.assertEqual(library.read_bytes(), original)
        gate.unlink()
        self.finish(building)
        self.assertEqual(library.read_bytes(), original)
        self.assertFalse(extra.exists())
        self.assertEqual(list((self.store / "staging").iterdir()), [])

    def test_a_build_gets_no_search_paths_from_the_caller(self):
        script = SETUP_BASE + 'env > "$LOG/environment"\n'
        (self.one / "tools/setup-base.sh").write_text(script)
        names = ("C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "OBJC_INCLUDE_PATH",
                 "PKG_CONFIG_SYSROOT_DIR", "CMAKE_PREFIX_PATH")
        self.link(self.one, "base", **{name: "/elsewhere" for name in names})
        self.assertNotIn("/elsewhere", (self.log / "environment").read_text())

    def test_prune_keeps_what_is_used_or_recent(self):
        self.link(self.one, "base")
        self.link(self.two, "top")
        used = Path(os.readlink(self.one / ".deps/base-1.0")).parents[1].name
        self.assertEqual(len(self.entries()), 2)
        self.finish(self.start("prune"))
        self.assertEqual(len(self.entries()), 2)  # asked for just now
        self.finish(self.start("prune", "--days", 0, "--dry-run"))
        self.assertEqual(len(self.entries()), 2)
        self.finish(self.start("prune", "--days", 0))
        self.assertEqual(self.entries(), [used])  # top is a copy: no tree needs the entry
        shutil.rmtree(self.one)
        output, _errors = self.finish(self.start("list"))
        self.assertIn("unused", output)
        foreign = [self.store / part / "somebody's" for part in ("entries", "staging")]
        for folder in foreign:
            folder.mkdir()
        self.finish(self.start("prune", "--days", 0))
        self.assertEqual(self.entries(), ["somebody's"])
        self.assertTrue(all(folder.is_dir() for folder in foreign))

    def test_prune_keeps_what_a_used_entry_was_built_with(self):
        self.driver.write_text(self.driver.read_text().replace(
            '"build/top": store.COPY', '"build/top": store.LINK'))
        self.link(self.one, "top")
        self.finish(self.start("prune", "--days", 0))
        self.assertEqual(len(self.entries()), 2)

    def test_prune_does_not_run_beside_a_build(self):
        gate = self.folder / "gate"
        gate.touch()
        building = self.start("link", "--root", self.one, "base", PAUSE=gate)
        self.wait_for((self.log / "builder").exists)
        _output, errors = self.finish(self.start("prune", "--days", 0), status=1)
        self.assertIn("try again", errors)
        self.finish(self.start("prune", "--days", 0, "--dry-run"))
        gate.unlink()
        self.finish(building)
        self.assertTrue((self.one / ".deps/base-1.0/.complete").is_file())

    def test_a_link_waits_for_prune(self):
        self.link(self.one, "base")
        with open(self.store / "locks/store", "a", encoding="utf-8") as pruning:
            fcntl.flock(pruning, fcntl.LOCK_EX)
            waiting = self.start("link", "--root", self.two, "base")
            time.sleep(0.5)
            self.assertIsNone(waiting.poll())
        _output, errors = self.finish(waiting)
        self.assertIn("Waiting until the store is pruned", errors)
        self.assertTrue((self.two / ".deps/base-1.0/.complete").is_file())

    def test_a_store_that_cannot_be_used_leaves_the_tree_to_itself(self):
        (self.folder / "file").touch()
        _output, errors = self.link(self.one, "base", PROSPEROTV_DEPS=self.folder / "file/store")
        self.assertIn("building in the checkout", errors)
        self.setup(self.one)
        self.link(self.one, "base", status=1, PROSPEROTV_DEPS="relative")

    def test_every_recipe_names_files_that_exist(self):
        listing = subprocess.run(
            [sys.executable, "-B", "-c",
             "import json, sys; sys.path.insert(0, sys.argv[1]); import deps_store as s; "
             "print(json.dumps({n: [r.command, r.inputs, r.needs] for n, r in s.RECIPES.items()}))",
             str(ROOT / "tools")], text=True, capture_output=True, check=True).stdout
        recipes = json.loads(listing)
        from_kit = {"tools/fetch-opengl-sdk.sh"}
        # assemble.sh copies these into the build tree's own tools folder.
        moved = {"tools/setup-native-text.sh", "tools/setup-curl-ps5.sh", "tools/build-lapy-helper.py"}
        for name, (command, inputs, needs) in recipes.items():
            self.assertLessEqual(set(needs), set(recipes))
            for relative in set(inputs) - from_kit:
                path = ROOT / ("opengl-ui" if relative in moved else "") / relative
                self.assertTrue(path.is_file(), f"{name}: {relative}")
            # A script that starts without this could write into an entry others use.
            for relative in set(re.findall(r"[\w/-]+\.sh", command)) - from_kit - moved:
                family = re.sub("-(host|ps5)$", "-$target", name)
                self.assertRegex((ROOT / relative).read_text(encoding="utf-8"),
                                 rf'deps_store\.py" link ({name}|"{re.escape(family)}")\n')


if __name__ == "__main__":
    unittest.main()
