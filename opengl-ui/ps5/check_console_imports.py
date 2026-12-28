#!/usr/bin/env python3
# ProsperoTV - Fails a build that imports a system function nobody has reviewed.
# Copyright (C) 2026 ThatGuyKalvin
# SPDX-License-Identifier: GPL-3.0-or-later
"""usage: check_console_imports.py --list LIST LINKED_ELF [STUB.so ...]

A public SDK stub listing a function does not mean the console gives it to this
app. When it does not, the import is null and calling it kills the app, which no
PC test shows. So every import of the linked program (the app's own and those of
the static libraries in it) must be on the reviewed list; console-imports.txt
explains its format.

LINKED_ELF is the linker's output before it is converted for the console: the
module writer turns every entry of its dynamic symbol table into an import, weak
ones included, and hashes the names afterwards. Weak imports are therefore
checked like any other. The stubs say which system module provides each import,
chosen as the writer does: the first needed module that lists it.
"""
import argparse
import re
import struct
import sys
from collections import namedtuple
from pathlib import Path

SHT_DYNAMIC = 6
SHT_DYNSYM = 11
DT_NEEDED = 1
DT_SONAME = 14
STB_WEAK = 2

STATUSES = ("console", "shipped", "reviewed", "suspect", "bad")
NEED_NOTE = ("console", "reviewed", "suspect", "bad")

Entry = namedtuple("Entry", "symbol status module note")
Elf = namedtuple("Elf", "undefined weak defined needed soname")


class CheckError(Exception):
    pass


def module_name(soname):
    """libkernel.sprx and libkernel.prx are the same module."""
    return soname.rsplit("/", 1)[-1].split(".", 1)[0]


def read_elf(path):
    try:
        data = Path(path).read_bytes()
    except OSError as error:
        raise CheckError(f"cannot read {path}: {error.strerror}") from error
    try:
        return parse_elf(data, path)
    except (struct.error, IndexError, ValueError) as error:
        raise CheckError(f"{path}: damaged ELF file ({error})") from error


def parse_elf(data, path):
    if data[:6] != b"\x7fELF\x02\x01":
        raise CheckError(f"{path}: not a 64-bit little-endian ELF file")
    table = struct.unpack_from("<Q", data, 0x28)[0]
    entry_size, count = struct.unpack_from("<HH", data, 0x3A)
    # name, type, flags, address, offset, size, link, info, alignment, entry size
    sections = [struct.unpack_from("<IIQQQQIIQQ", data, table + i * entry_size)
                for i in range(count)]

    def content(section):
        return data[section[4]:section[4] + section[5]]

    def string(section, offset):
        strings = content(sections[section[6]])
        return strings[offset:strings.index(b"\0", offset)].decode("ascii")

    undefined, weak, defined, needed, soname = [], set(), set(), [], ""
    symbols = [s for s in sections if s[1] == SHT_DYNSYM]
    if not symbols:
        raise CheckError(f"{path}: no dynamic symbol table, so its imports cannot be read")
    for section in symbols:
        for name, info, _, index, _, _ in list(struct.iter_unpack("<IBBHQQ",
                                                                  content(section)))[1:]:
            symbol = string(section, name)
            if index != 0:
                defined.add(symbol)
                continue
            undefined.append(symbol)
            if info >> 4 == STB_WEAK:
                weak.add(symbol)
    for section in sections:
        if section[1] != SHT_DYNAMIC:
            continue
        for tag, value in struct.iter_unpack("<qQ", content(section)):
            if tag == 0:
                break
            if tag == DT_NEEDED:
                needed.append(module_name(string(section, value)))
            elif tag == DT_SONAME:
                soname = module_name(string(section, value))
    return Elf(undefined, weak, defined, needed, soname)


def read_list(path):
    """Two dictionaries: entries by symbol, and `*` entries by module."""
    try:
        text = Path(path).read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError) as error:
        raise CheckError(f"cannot read {path}: {error}") from error
    symbols, modules, previous = {}, {}, ("", "")
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        fields, _, note = line.partition("#")
        fields, note = fields.split(), note.strip()

        def wrong(why):
            raise CheckError(f"{path}:{number}: {why}: {line.strip()}")

        if len(fields) not in (2, 3):
            wrong("expected `symbol status [module] [# note]`")
        symbol, status = fields[:2]
        module = fields[2] if len(fields) == 3 else ""
        if symbol != "*" and not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", symbol):
            wrong("not a symbol name")
        if status not in STATUSES:
            wrong(f"status must be one of {', '.join(STATUSES)}")
        if module and not re.fullmatch(r"[A-Za-z0-9_]+", module):
            wrong("a module is written without its extension")
        if status in NEED_NOTE and not note:
            wrong(f"a {status} entry needs a note saying why")
        if symbol == "*" and (status != "bad" or not module):
            wrong("`*` can only mark a named module as bad")
        key = (symbol, module if symbol == "*" else "")
        if key == previous:
            wrong("listed twice")
        if key < previous:
            wrong("out of order (sort by symbol, capitals first, as LC_ALL=C sort does)")
        previous = key
        entry = Entry(symbol, status, module, note)
        if symbol == "*":
            modules[module] = entry
        else:
            symbols[symbol] = entry
    if not symbols:
        raise CheckError(f"{path}: the list is empty")
    return symbols, modules


def check(elf, stubs, symbols, modules):
    """The problems that fail the build, and the warnings that do not."""
    by_module = {}
    for stub in stubs:
        by_module.setdefault(stub.soname, stub)
    providers = [by_module[name] for name in elf.needed if name in by_module]
    problems, warnings = [], []
    for symbol in sorted(set(elf.undefined)):
        module = next((stub.soname for stub in providers if symbol in stub.defined), "")
        label = symbol + (f" (from {module})" if module else "")
        if symbol in elf.weak:
            label += " (weak)"
        entry = symbols.get(symbol)
        if entry is None and module in modules:
            problems.append(f"{label}: known bad module: {modules[module].note}")
        elif entry is None:
            problems.append(f"{label}: not on the reviewed list")
        elif entry.status == "bad":
            problems.append(f"{label}: known bad: {entry.note}")
        elif module and entry.module and module != entry.module:
            problems.append(f"{label}: reviewed as coming from {entry.module}, "
                            "so this is a different import")
        elif entry.status == "suspect":
            warnings.append(f"{label}: allowed, but may be missing on the console: {entry.note}")
    return problems, warnings


ADVICE = """
A PC build links these, but the console may not provide them: calling a missing
one jumps to address 0 and kills the app (see #100). For each one:
  1. Prefer a function the list already has, or define it in the app (as
     src/update_kit/console_curl.c does for isatty).
  2. If a library brought it in, the linker names it: add `-y SYMBOL` to the link.
  3. If it has to stay, make the app call it on a console, then add a line like
       SYMBOL reviewed MODULE  # who calls it, and how you know it exists
     to {list}, in order. A public SDK stub is not proof.
"""


def main(arguments=None):
    parser = argparse.ArgumentParser(description="Checks the app's system imports.")
    parser.add_argument("--list", required=True)
    parser.add_argument("elf")
    parser.add_argument("stubs", nargs="*")
    options = parser.parse_args(arguments)
    try:
        symbols, modules = read_list(options.list)
        elf = read_elf(options.elf)
        if not elf.undefined:
            raise CheckError(f"{options.elf}: imports nothing, so this is not the linked app")
        problems, warnings = check(elf, [read_elf(stub) for stub in options.stubs],
                                   symbols, modules)
    except CheckError as error:
        print(f"console imports: {error}", file=sys.stderr)
        return 2
    for warning in warnings:
        print(f"warning: {warning}")
    if problems:
        print(f"console imports: {len(problems)} not allowed:", file=sys.stderr)
        for problem in problems:
            print(f"  {problem}", file=sys.stderr)
        print(ADVICE.format(list="opengl-ui/ps5/console-imports.txt"), file=sys.stderr)
        return 1
    print(f"Console imports: {len(set(elf.undefined))}, all on the reviewed list.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
