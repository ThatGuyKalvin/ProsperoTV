#!/usr/bin/env python3
# ProsperoTV - Picture comparison: differences, sizes, missing and damaged files.
# Copyright (C) 2026 ThatGuyKalvin
# SPDX-License-Identifier: GPL-3.0-or-later

import base64
import importlib.util
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib


ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / "opengl-ui/tools/compare-snapshots.py"
SPEC = importlib.util.spec_from_file_location("compare_snapshots", TOOL)
compare = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(compare)


def picture(width=16, height=9, color=(40, 80, 120, 255)):
    return bytearray(bytes(color) * (width * height))


def paint(pixels, width, x, y, color):
    at = (y * width + x) * 4
    pixels[at:at + 4] = bytes(color)


def filtered_png(width, height, channels, pixels):
    """A PNG that uses every row filter in turn, as image libraries write them."""
    stride = width * channels
    raw = bytearray()
    for row in range(height):
        kind = row % 5
        raw.append(kind)
        for i in range(stride):
            here = pixels[row * stride + i]
            left = pixels[row * stride + i - channels] if i >= channels else 0
            up = pixels[(row - 1) * stride + i] if row else 0
            corner = pixels[(row - 1) * stride + i - channels] if row and i >= channels else 0
            guess = left + up - corner
            paeth = min((left, up, corner), key=lambda value: abs(guess - value))
            raw.append((here - (0, left, up, (left + up) // 2, paeth)[kind]) & 255)
    out = [compare.SIGNATURE]
    header = struct.pack(">IIBBBBB", width, height, 8, 2 if channels == 3 else 6, 0, 0, 0)
    for name, body in ((b"IHDR", header), (b"IDAT", zlib.compress(raw)), (b"IEND", b"")):
        out.append(struct.pack(">I", len(body)) + name + body)
        out.append(struct.pack(">I", zlib.crc32(name + body)))
    return b"".join(out)


class SnapshotCompareTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.before, self.after = self.root / "before", self.root / "after"
        self.before.mkdir()
        self.after.mkdir()
        for side in (self.before, self.after):
            self.save(side, "same", picture())

    def save(self, side, name, pixels, width=16, height=9):
        (side / f"{name}.png").write_bytes(compare.encode_png(width, height, bytes(pixels)))

    def run_tool(self, *options):
        done = subprocess.run([sys.executable, TOOL, self.before, self.after,
                               self.root / "report", *options],
                              capture_output=True, text=True, check=False)
        page = self.root / "report/index.html"
        return done, page.read_text(encoding="utf-8") if page.exists() else ""

    def results(self, **options):
        return compare.compare_folders(self.before, self.after, **options)

    def test_equal_sets_report_no_change(self):
        done, page = self.run_tool()
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertIn("0 changed, 1 unchanged", done.stdout)
        self.assertNotIn("<img", page)

    def test_the_same_pixels_in_another_encoding_are_equal(self):
        pixels = bytes(range(192)) * 3
        (self.before / "same.png").write_bytes(compare.encode_png(16, 9, pixels))
        (self.after / "same.png").write_bytes(filtered_png(16, 9, 4, pixels))
        self.assertEqual(self.results()["same.png"]["status"], "same")

    def test_a_changed_region_is_found_and_shown(self):
        pixels = picture()
        for x, y in ((3, 2), (4, 2), (6, 5)):
            paint(pixels, 16, x, y, (255, 80, 120, 255))
        self.save(self.before, "screen", picture())
        self.save(self.after, "screen", pixels)
        result = self.results()["screen.png"]
        self.assertEqual(result["status"], "changed")
        self.assertEqual(result["box"], (3, 2, 4, 4))
        self.assertIn("3 pixels", result["note"])
        shown = base64.b64decode(result["pictures"]["difference"].split(",")[1])
        width, height, difference = compare.decode_png(shown)
        marked = [at // 4 for at in range(0, len(difference), 4)
                  if difference[at:at + 4] == bytes(compare.HIGHLIGHT)]
        self.assertEqual((width, height), (16, 9))
        self.assertEqual(marked, [2 * 16 + 3, 2 * 16 + 4, 5 * 16 + 6])

        done, page = self.run_tool()
        self.assertEqual(done.returncode, 1, done.stderr)
        self.assertEqual(re.findall(r"alt='([^']+)'", page),
                         ["screen, before", "screen, after", "screen, difference"])
        self.assertIn("| screen | changed |", (self.root / "report/summary.md").read_text())

    def test_the_tolerance_holds_for_every_channel_in_both_directions(self):
        for channel in range(4):
            for base, moved in ((100, 102), (100, 98), (0, 2), (255, 253)):
                old = picture(color=(base,) * 4)
                new = bytearray(old)
                new[5 * 4 + channel] = moved
                mask = compare.changed_pixels(bytes(old), bytes(new), 2)
                self.assertEqual(mask.count(1), 0, (channel, base, moved))
                mask = compare.changed_pixels(bytes(old), bytes(new), 1)
                self.assertEqual([at for at, hit in enumerate(mask) if hit], [5])
        # The largest step beside an untouched channel does not leak into it.
        old, new = picture(color=(0, 255, 0, 255)), picture(color=(255, 0, 255, 0))
        self.assertEqual(compare.changed_pixels(bytes(old), bytes(new), 64).count(1), 16 * 9)

    def test_a_difference_within_the_tolerance_is_noted_not_reported(self):
        self.save(self.after, "same", picture(color=(41, 79, 122, 255)))
        result = self.results()["same.png"]
        self.assertEqual(result["status"], "same")
        self.assertIn("at most 2", result["note"])
        self.assertEqual(self.run_tool("--tolerance", "1")[0].returncode, 1)

    def test_another_size_is_a_change(self):
        self.save(self.after, "same", picture(8, 9), 8, 9)
        result = self.results()["same.png"]
        self.assertEqual((result["status"], result["note"]), ("changed", "size 16x9 to 8x9"))
        self.assertEqual(set(result["pictures"]), {"before", "after"})
        self.assertEqual(self.run_tool()[0].returncode, 1)

    def test_pictures_on_one_side_only_are_added_or_removed(self):
        self.save(self.before, "gone", picture())
        self.save(self.after, "new", picture())
        results = self.results()
        self.assertEqual(results["gone.png"]["status"], "removed")
        self.assertEqual(results["new.png"]["status"], "added")
        done, page = self.run_tool()
        self.assertEqual(done.returncode, 1, done.stderr)
        self.assertEqual(re.findall(r"alt='([^']+)'", page), ["gone, before", "new, after"])

    def test_damaged_pictures_are_errors(self):
        good = (self.after / "same.png").read_bytes()
        flipped = bytearray(good)
        flipped[-20] ^= 1
        for data in (b"", b"not a picture", good[:-14], good[:40], bytes(flipped)):
            (self.after / "same.png").write_bytes(data)
            done, page = self.run_tool()
            self.assertEqual(done.returncode, 2, data[:20])
            self.assertIn("error    same.png", done.stdout)
            self.assertIn("same, before", page)
        # Damaged in the same way on both sides is not "no change".
        (self.before / "same.png").write_bytes(good[:40])
        (self.after / "same.png").write_bytes(good[:40])
        self.assertEqual(self.run_tool()[0].returncode, 2)

    def test_folders_without_pictures_are_errors(self):
        (self.after / "same.png").unlink()
        done, _ = self.run_tool()
        self.assertEqual(done.returncode, 2)
        self.assertIn("no pictures in", done.stderr)

    def test_every_row_filter_is_read(self):
        for channels in (3, 4):
            pixels = bytes((i * 37 + i // 7) & 255 for i in range(11 * 10 * channels))
            width, height, rgba = compare.decode_png(filtered_png(11, 10, channels, pixels))
            self.assertEqual((width, height), (11, 10))
            for channel in range(channels):
                self.assertEqual(rgba[channel::4], pixels[channel::channels])
            if channels == 3:
                self.assertEqual(set(rgba[3::4]), {255})

    def test_pictures_are_written_and_halved_exactly(self):
        pixels = bytes((i * 91 + i // 5) & 255 for i in range(7 * 5 * 4))
        self.assertEqual(compare.decode_png(compare.encode_png(7, 5, pixels)), (7, 5, pixels))
        width, height, small = compare.halve(7, 5, bytes([10, 20, 30, 255]) * 35)
        self.assertEqual((width, height, small), (3, 2, bytes([10, 20, 30, 255]) * 6))


if __name__ == "__main__":
    unittest.main()
