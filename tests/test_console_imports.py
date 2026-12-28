#!/usr/bin/env python3
# ProsperoTV - The check of the app's system imports, on made-up ELF files.
# Copyright (C) 2026 ThatGuyKalvin
# SPDX-License-Identifier: GPL-3.0-or-later

from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CHECKER = ROOT / "opengl-ui/ps5/check_console_imports.py"
LIST = ROOT / "opengl-ui/ps5/console-imports.txt"


def make_elf(undefined=(), weak=(), defined=(), needed=(), soname=None):
    """A minimal ELF file: dynamic strings, symbols and entries, nothing to run."""
    strings = bytearray(b"\0")

    def add(text):
        offset = len(strings)
        strings.extend(text.encode() + b"\0")
        return offset

    symbols = bytes(24)
    for names, binding, section in ((undefined, 1, 0), (weak, 2, 0), (defined, 1, 1)):
        for name in names:
            symbols += struct.pack("<IBBHQQ", add(name), binding << 4, 0, section, 0, 0)
    dynamic = b"".join(struct.pack("<qQ", 1, add(name)) for name in needed)
    if soname:
        dynamic += struct.pack("<qQ", 14, add(soname))
    dynamic += bytes(16)
    data, sections = bytearray(64), [bytes(64)]
    for kind, content in ((3, bytes(strings)), (11, symbols), (6, dynamic)):
        sections.append(struct.pack("<IIQQQQIIQQ", 0, kind, 0, 0, len(data), len(content),
                                    0 if kind == 3 else 1, 0, 1, 0))
        data += content
    data[:64] = struct.pack("<16sHHIQQQIHHHHHH", b"\x7fELF\x02\x01\x01", 3, 62, 1, 0, 0,
                            len(data), 0, 64, 0, 0, 64, len(sections), 0)
    return bytes(data) + b"".join(sections)


class ConsoleImportsTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)

    def run_check(self, elf, entries, stubs=()):
        """The checker's exit code and everything it said."""
        (self.folder / "app.elf").write_bytes(elf)
        listed = LIST
        if entries is not None:
            listed = self.folder / "list.txt"
            listed.write_text(entries, encoding="utf-8")
        paths = []
        for index, stub in enumerate(stubs):
            paths.append(self.folder / f"stub{index}.so")
            paths[-1].write_bytes(stub)
        result = subprocess.run([sys.executable, str(CHECKER), "--list", str(listed),
                                 str(self.folder / "app.elf"), *map(str, paths)],
                                capture_output=True, text=True, check=False)
        self.assertNotIn("Traceback", result.stderr)
        return result.returncode, result.stdout + result.stderr

    def test_known_imports_pass(self):
        code, output = self.run_check(make_elf(["open", "close"], ["read"]),
                                      "close shipped\nopen console libkernel # seen\n"
                                      "read shipped\nwrite shipped\n")
        self.assertEqual(code, 0, output)
        self.assertIn("3, all on the reviewed list", output)

    def test_unknown_import_fails_and_says_what_to_do(self):
        kernel = make_elf(defined=["open", "futimens"], soname="libkernel.sprx")
        code, output = self.run_check(
            make_elf(["open", "futimens"], needed=["libkernel.sprx"]), "open shipped\n", [kernel])
        self.assertEqual(code, 1, output)
        self.assertIn("futimens (from libkernel): not on the reviewed list", output)
        self.assertIn("console-imports.txt", output)
        self.assertNotIn("open (", output)

    def test_weak_import_is_checked_too(self):
        code, output = self.run_check(make_elf(["open"], ["maybe"]), "open shipped\n")
        self.assertEqual(code, 1)
        self.assertIn("maybe (weak): not on the reviewed list", output)

    def test_known_bad_import_fails_with_its_note(self):
        code, output = self.run_check(make_elf(["open", "openat"]),
                                      "open shipped\nopenat bad # see #100\n")
        self.assertEqual(code, 1)
        self.assertIn("openat: known bad: see #100", output)

    def test_bad_module_covers_unlisted_imports_only(self):
        system = make_elf(defined=["readlink", "linkat"], soname="libkernel_sys.sprx")
        listed = "* bad libkernel_sys # not for titles\nreadlink suspect libkernel_sys # unused\n"
        elf = make_elf(["readlink", "linkat"], needed=["libkernel_sys.sprx"])
        code, output = self.run_check(elf, listed, [system])
        self.assertEqual(code, 1)
        self.assertIn("linkat (from libkernel_sys): known bad module: not for titles", output)
        self.assertIn("warning: readlink (from libkernel_sys): allowed", output)
        code, output = self.run_check(make_elf(["readlink"], needed=["libkernel_sys.sprx"]),
                                      listed, [system])
        self.assertEqual(code, 0, output)

    def test_import_that_moved_to_another_module_fails(self):
        stubs = [make_elf(defined=["open"], soname="libkernel_sys.sprx"),
                 make_elf(defined=["open"], soname="libkernel.sprx")]
        listed = "open shipped libkernel\n"
        # Both have it: the first module the program needs provides it, as in the writer.
        code, output = self.run_check(
            make_elf(["open"], needed=["libkernel.sprx", "libkernel_sys.sprx"]), listed, stubs)
        self.assertEqual(code, 0, output)
        code, output = self.run_check(make_elf(["open"], needed=["libkernel_sys.sprx"]), listed,
                                      stubs)
        self.assertEqual(code, 1)
        self.assertIn("reviewed as coming from libkernel", output)

    def test_malformed_lists_fail(self):
        for entries, reason in (
                ("", "empty"),
                ("# only a comment\n", "empty"),
                ("open\n", "expected `symbol status"),
                ("open shipped libkernel extra\n", "expected `symbol status"),
                ("open fine\n", "status must be one of"),
                ("op-en shipped\n", "not a symbol name"),
                ("open shipped libkernel.sprx\n", "without its extension"),
                ("open shipped\nclose shipped\n", "out of order"),
                ("open shipped\nopen shipped\n", "listed twice"),
                ("openat bad\n", "needs a note"),
                ("open console #\n", "needs a note"),
                ("* shipped libkernel\nopen shipped\n", "can only mark"),
                ("* bad # which module?\nopen shipped\n", "can only mark")):
            with self.subTest(entries=entries):
                code, output = self.run_check(make_elf(["open"]), entries)
                self.assertEqual(code, 2, output)
                self.assertIn(reason, output)

    def test_unreadable_program_fails(self):
        for data in (b"", b"not an ELF file", make_elf(["open"])[:200], make_elf()):
            with self.subTest(size=len(data)):
                self.assertEqual(self.run_check(data, "open shipped\n")[0], 2)

    def test_committed_list(self):
        self.assertEqual(self.run_check(make_elf(["open", "scePadRead"]), None)[0], 0)
        code, output = self.run_check(make_elf(["openat", "isatty"]), None)
        self.assertEqual(code, 1)
        self.assertIn("openat: known bad: #100", output)
        self.assertIn("isatty: known bad", output)


if __name__ == "__main__":
    unittest.main()
