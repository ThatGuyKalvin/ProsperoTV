#!/usr/bin/env python3
# ProsperoTV - Checks the interface's include graph against its layers.
# Copyright (C) 2026 ThatGuyKalvin
# SPDX-License-Identifier: GPL-3.0-or-later
"""Checks the include graph against opengl-ui/tools/layers.txt.

usage: check-layers.py [--root DIR] [--config FILE] [--graph]

Each scanned file belongs to a module (its path without the extension) and
each module to a layer. It fails on an include between layers that the rules
and allowances do not cover, on an allowance larger than the tree needs, on a
cycle between modules that is not listed, and on a forbidden symbol. Includes
that resolve to no scanned file (system and kit headers) are ignored.
--graph prints every resolved include instead.
"""

import argparse
import collections
import fnmatch
import os
import re
import sys

SOURCE_EXTENSIONS = (".c", ".cc", ".cpp", ".h", ".hpp", ".inc")
HEADER_EXTENSIONS = (".h", ".hpp", ".inc")
INCLUDE = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]')
# Comments and string and character literals are blanked before symbol checks.
NOISE = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.S)


class ConfigError(Exception):
    pass


class Config:
    def __init__(self):
        self.scans = []          # (dir, prefix)
        self.pairs = set()       # frozensets of two scan dirs whose headers and sources form one module
        self.include_paths = []
        self.modules = []        # (pattern, layer), in file order
        self.layers = []
        self.edges = set()       # (from layer, to layer)
        self.allows = {}         # (file, target) -> (count, line number)
        self.cycles = {}         # frozenset of modules -> line number
        self.forbidden = collections.defaultdict(list)  # layer or module -> symbols


def parse_config(path):
    config = Config()
    with open(path, encoding="utf-8") as source:
        for number, raw in enumerate(source, 1):
            line, _, reason = raw.partition("#")
            line, reason = line.strip(), reason.strip()
            if not line:
                continue
            words = line.split()
            where = f"{path}:{number}"
            head = words[0]
            if head in ("allow", "cycle-allowed") and not reason:
                raise ConfigError(f"{where}: {head} needs a '# reason'")
            if head == "scan" and len(words) in (2, 3):
                config.scans.append((words[1], words[2] if len(words) == 3 else ""))
            elif head == "pair" and len(words) == 3:
                config.pairs.add(frozenset(words[1:]))
            elif head == "include-path" and len(words) == 2:
                config.include_paths.append(words[1])
            elif head == "layers" and len(words) > 1:
                config.layers.extend(words[1:])
            elif head == "allow" and len(words) == 5 and words[2] == "->" and re.fullmatch(r"x[1-9]\d*", words[4]):
                key = (words[1], words[3])
                if key in config.allows:
                    raise ConfigError(f"{where}: allowance {words[1]} -> {words[3]} is listed twice")
                config.allows[key] = (int(words[4][1:]), number)
            elif head == "cycle-allowed" and len(words) > 2:
                members = frozenset(words[1:])
                if members in config.cycles:
                    raise ConfigError(f"{where}: cycle-allowed {' '.join(sorted(members))} is listed twice")
                config.cycles[members] = number
            elif head == "forbid" and len(words) > 2:
                for name in words[2:]:
                    config.forbidden[name].append(words[1])
            elif len(words) > 2 and words[1] == "->":
                for target in words[2:]:
                    config.edges.add((words[0], target))
            elif len(words) == 2:
                if any(pattern == words[0] for pattern, _ in config.modules):
                    raise ConfigError(f"{where}: module '{words[0]}' is listed twice")
                config.modules.append((words[0], words[1]))
            else:
                raise ConfigError(f"{where}: cannot read '{line}'")
    known = set(config.layers)
    used = [layer for _, layer in config.modules] + [l for edge in config.edges for l in edge]
    for layer in used:
        if layer not in known:
            raise ConfigError(f"{path}: layer '{layer}' is not in the layers line")
    for target in config.forbidden:
        if target not in known and not any(fnmatch.fnmatchcase(target, p) for p, _ in config.modules):
            raise ConfigError(f"{path}: forbid names '{target}', which is neither a layer nor a listed module")
    return config


class Tree:
    def __init__(self, root, config):
        self.root = root
        self.names = {}          # repo path -> display name
        self.scan_of = {}        # repo path -> scan dir
        for directory, prefix in config.scans:
            base = os.path.join(root, directory)
            for folder, _, files in os.walk(base):
                for name in files:
                    if not name.endswith(SOURCE_EXTENSIONS):
                        continue
                    path = os.path.relpath(os.path.join(folder, name), root)
                    display = prefix + os.path.relpath(path, directory).replace(os.sep, "/")
                    if display in self.names.values():
                        raise ConfigError(f"two scanned files are both named {display}")
                    self.names[path] = display
                    self.scan_of[path] = directory
        self.check_modules(config)
        self.search = [os.path.normpath(p) for p in config.include_paths]
        self.includes = collections.defaultdict(list)  # display -> [(line, target display)]
        for path, display in self.names.items():
            with open(os.path.join(root, path), encoding="utf-8", errors="replace") as source:
                for number, text in enumerate(source, 1):
                    match = INCLUDE.match(text)
                    target = match and self.resolve(path, match.group(2), match.group(1) == '"', number)
                    if target:
                        self.includes[display].append((number, self.names[target]))

    def check_modules(self, config):
        """Two roots may share a module name only as a declared pair, one header and one source."""
        files = collections.defaultdict(list)
        for path, display in self.names.items():
            files[module_of(display)].append(path)
        for module, paths in sorted(files.items()):
            roots = {self.scan_of[p] for p in paths}
            if len(roots) == 1:
                continue
            headers = [p for p in paths if p.endswith(HEADER_EXTENSIONS)]
            if len(roots) > 2 or frozenset(roots) not in config.pairs or len(headers) != 1 or len(paths) != 2:
                raise ConfigError(f"module '{module}' is made of files from different roots: "
                                  + ", ".join(sorted(paths)))

    def resolve(self, path, name, quoted, number):
        folders = ([os.path.dirname(path)] if quoted else []) + self.search
        found = []
        for folder in folders:
            candidate = os.path.normpath(os.path.join(folder, name))
            if candidate in self.names and candidate not in found:
                found.append(candidate)
        if len(found) > 1:
            raise ConfigError(f"{path}:{number}: '{name}' could be any of " + ", ".join(found))
        return found[0] if found else None

    def text(self, display):
        path = next(p for p, d in self.names.items() if d == display)
        with open(os.path.join(self.root, path), encoding="utf-8", errors="replace") as source:
            return source.read()


def module_of(display):
    return os.path.splitext(display)[0]


def layer_of(module, config):
    for pattern, layer in config.modules:
        if pattern == module:
            return layer
    for pattern, layer in config.modules:
        if fnmatch.fnmatchcase(module, pattern):
            return layer
    return None


def strongly_connected(graph):
    """Tarjan's algorithm, iterative; returns the components with more than one module."""
    index, low, stack, on_stack, found = {}, {}, [], set(), []
    counter = 0
    for start in sorted(graph):
        if start in index:
            continue
        work = [(start, iter(sorted(graph[start])))]
        index[start] = low[start] = counter
        counter += 1
        stack.append(start)
        on_stack.add(start)
        while work:
            node, children = work[-1]
            child = next(children, None)
            if child is not None:
                if child not in index:
                    index[child] = low[child] = counter
                    counter += 1
                    stack.append(child)
                    on_stack.add(child)
                    work.append((child, iter(sorted(graph[child]))))
                elif child in on_stack:
                    low[node] = min(low[node], index[child])
                continue
            work.pop()
            if work:
                low[work[-1][0]] = min(low[work[-1][0]], low[node])
            if low[node] == index[node]:
                component = []
                while True:
                    member = stack.pop()
                    on_stack.discard(member)
                    component.append(member)
                    if member == node:
                        break
                if len(component) > 1:
                    found.append(frozenset(component))
    return found


def check(root, config_path):
    config = parse_config(config_path)
    tree = Tree(root, config)
    errors = []
    layers = {}
    for display in sorted(tree.names.values()):
        module = module_of(display)
        layer = layer_of(module, config)
        if layer is None:
            errors.append(f"{display}: module '{module}' has no layer; add '{module} <layer>' to layers.txt")
        layers[display] = layer

    present = {module_of(display) for display in tree.names.values()}
    for target in sorted(set(config.forbidden) - set(config.layers) - present):
        errors.append(f"{config_path}: forbid names module '{target}', which has no files")

    # Includes and symbols that need an allowance, with where they are.
    needed = collections.defaultdict(list)
    for display, includes in sorted(tree.includes.items()):
        for number, target in includes:
            a, b = layers[display], layers[target]
            if a and b and a != b and (a, b) not in config.edges:
                needed[(display, target)].append(f"{display}:{number} ({a} -> {b})")
    for display, layer in sorted(layers.items()):
        module = module_of(display)
        symbols = list(dict.fromkeys(config.forbidden.get(layer, []) + config.forbidden.get(module, [])))
        if not symbols:
            continue
        text = NOISE.sub(lambda m: re.sub(r"[^\n]", " ", m.group(0)), tree.text(display))
        for symbol in symbols:
            body = re.escape(symbol[:-1]) + r"\s*\(" if symbol.endswith("(") else re.escape(symbol)
            pattern = (r"\b" if re.match(r"\w", symbol) else "") + body
            for match in re.finditer(pattern, text):
                number = text.count("\n", 0, match.start()) + 1
                name = layer if symbol in config.forbidden.get(layer, []) else module
                needed[(display, symbol)].append(f"{display}:{number} ('{symbol}' in {name})")

    for key in sorted(set(needed) | set(config.allows)):
        found = len(needed.get(key, []))
        allowed, number = config.allows.get(key, (0, None))
        if found > allowed:
            label = "not allowed" if allowed == 0 else f"x{found}, allowed x{allowed}"
            errors.append(f"{key[0]} -> {key[1]} {label}: " + "; ".join(needed[key]))
        elif found < allowed:
            fix = f"lower the count to x{found}" if found else "lower the count: remove the line"
            errors.append(f"{config_path}:{number}: allow {key[0]} -> {key[1]} x{allowed}, the tree has x{found}; {fix}")

    graph = collections.defaultdict(set)
    links = collections.defaultdict(list)
    for display, includes in tree.includes.items():
        for number, target in includes:
            a, b = module_of(display), module_of(target)
            graph[a]
            graph[b]
            if a != b:
                graph[a].add(b)
                links[(a, b)].append(f"{display}:{number} -> {target}")
    components = strongly_connected(graph)
    for component in sorted(components, key=sorted):
        if component in config.cycles:
            continue
        inside = sorted(l for (a, b), ls in links.items() if a in component and b in component for l in ls)
        errors.append(f"new cycle between {' '.join(sorted(component))}: " + "; ".join(inside))
    for component, number in sorted(config.cycles.items(), key=lambda item: item[1]):
        if component not in components:
            errors.append(f"{config_path}:{number}: cycle-allowed {' '.join(sorted(component))} is no longer "
                          "a cycle as listed; update or remove the line")

    total = sum(len(v) for v in tree.includes.values())
    return errors, f"{len(tree.names)} files, {total} includes, {len(config.allows)} allowances, {len(components)} cycles"


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", default=os.path.normpath(os.path.join(here, "../..")))
    parser.add_argument("--config", default=os.path.join(here, "layers.txt"))
    parser.add_argument("--graph", action="store_true")
    args = parser.parse_args()
    try:
        if args.graph:
            config = parse_config(args.config)
            tree = Tree(args.root, config)
            for display, includes in sorted(tree.includes.items()):
                for number, target in includes:
                    print(f"{display}:{number} -> {target}  "
                          f"[{layer_of(module_of(display), config)} -> {layer_of(module_of(target), config)}]")
            return 0
        shown = os.path.relpath(args.config)
        errors, summary = check(args.root, args.config if shown.startswith("..") else shown)
    except (ConfigError, OSError) as error:
        print(f"check-layers: {error}", file=sys.stderr)
        return 2
    for error in errors:
        print(f"check-layers: {error}", file=sys.stderr)
    if errors:
        print(f"check-layers: {len(errors)} problem(s); see opengl-ui/README.md (Layers)", file=sys.stderr)
        return 1
    print(f"Layers passed: {summary}.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
