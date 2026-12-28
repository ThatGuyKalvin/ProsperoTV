#!/usr/bin/env python3
# ProsperoTV - Compare two sets of interface pictures and write an HTML report.
# Copyright (C) 2026 ThatGuyKalvin
# SPDX-License-Identifier: GPL-3.0-or-later
"""usage: compare-snapshots.py <before dir> <after dir> <report dir>

Pairs the PNG files of the two folders by name and writes to <report dir>:
  index.html  one self-contained page: before, after and the difference
  summary.md  the same result as a short Markdown table (for a CI job summary)

Exit status: 0 no visible change, 1 pictures changed, were added or removed,
2 the comparison could not be made (an unreadable picture, an empty folder).

Both sets are meant to come from the same machine, where the walk of
host-snapshots.sh gives the same bytes every time: there is no noise to hide.
The tolerance is only for a change in the code that moves the rounding of a
colour without anybody being able to see it.
"""
import argparse
import base64
import html
import os
import struct
import sys
import zlib
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

# A pixel changed when any channel moved by more than this (of 255). One such pixel is a change.
TOLERANCE = 2
# Above this many pictures to show, the page holds them at half size (it stays below ~100 MB).
FULL_SIZE_LIMIT = 16
MAX_PIXELS = 64_000_000
SIGNATURE = b"\x89PNG\r\n\x1a\n"
HIGHLIGHT = (255, 0, 200, 255)

SAME, CHANGED, ADDED, REMOVED, ERROR = "same", "changed", "added", "removed", "error"


class PictureError(Exception):
    """A file that is not a PNG this tool can read."""


# ---- PNG files -------------------------------------------------------------------
#
# The standard library has no pictures, and a loop over the eight million bytes of
# one takes seconds in Python. So whole pictures are handled as one long integer
# (its bytes are lanes that are computed side by side) or by slices.


def read_chunks(data):
    """The header and the compressed pixels, with every checksum checked."""
    if not data.startswith(SIGNATURE):
        raise PictureError("not a PNG file")
    at, header, pixels, ended = len(SIGNATURE), None, [], False
    while at + 12 <= len(data) and not ended:
        length, kind = struct.unpack_from(">I4s", data, at)
        body = data[at + 8:at + 8 + length]
        checksum = data[at + 8 + length:at + 12 + length]
        if len(checksum) != 4:
            break
        if zlib.crc32(kind + body) != int.from_bytes(checksum, "big"):
            raise PictureError(f"damaged: wrong checksum in {kind!r}")
        if kind == b"IHDR" and length == 13:
            header = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            pixels.append(body)
        ended = kind == b"IEND"
        at += 12 + length
    if not ended or header is None or not pixels:
        raise PictureError("damaged: the file is cut short")
    return header, b"".join(pixels)


def unfilter(raw, width, height, channels):
    """Undoes PNG's row filters. The walk writes none, which needs no loop over bytes."""
    stride = width * channels
    if not any(raw[::stride + 1]):
        return b"".join(raw[row * (stride + 1) + 1:(row + 1) * (stride + 1)]
                        for row in range(height))
    out = bytearray()
    above = bytes(stride)
    for row in range(height):
        start = row * (stride + 1)
        kind = raw[start]
        line = bytearray(raw[start + 1:start + 1 + stride])
        if kind == 1:
            for i in range(channels, stride):
                line[i] = (line[i] + line[i - channels]) & 255
        elif kind == 2:
            line = bytearray((a + b) & 255 for a, b in zip(line, above))
        elif kind == 3:
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                line[i] = (line[i] + (left + above[i]) // 2) & 255
        elif kind == 4:
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                corner = above[i - channels] if i >= channels else 0
                up = above[i]
                to_left, to_up = abs(up - corner), abs(left - corner)
                to_corner = abs(left + up - 2 * corner)
                if to_left <= to_up and to_left <= to_corner:
                    line[i] = (line[i] + left) & 255
                else:
                    line[i] = (line[i] + (up if to_up <= to_corner else corner)) & 255
        elif kind != 0:
            raise PictureError(f"damaged: unknown row filter {kind}")
        out += line
        above = line
    return bytes(out)


def decode_png(data):
    """(width, height, RGBA bytes) of an 8-bit RGB or RGBA picture."""
    (width, height, depth, color, _, _, interlace), packed = read_chunks(data)
    if depth != 8 or color not in (2, 6) or interlace != 0:
        raise PictureError("only 8-bit RGB and RGBA pictures without interlacing are read")
    if width == 0 or height == 0 or width * height > MAX_PIXELS:
        raise PictureError(f"unusable size {width}x{height}")
    channels = 3 if color == 2 else 4
    expected = height * (width * channels + 1)
    try:
        raw = zlib.decompressobj().decompress(packed, expected + 1)
    except zlib.error as error:
        raise PictureError(f"damaged: {error}") from None
    if len(raw) != expected:
        raise PictureError("damaged: the pixels do not fill the picture")
    pixels = unfilter(raw, width, height, channels)
    if channels == 3:
        rgba = bytearray(b"\xff") * (width * height * 4)
        for channel in range(3):
            rgba[channel::4] = pixels[channel::3]
        pixels = bytes(rgba)
    return width, height, pixels


def lanes(pattern, size):
    """`pattern` repeated over `size` bytes, as one integer."""
    return int.from_bytes((pattern * (size // len(pattern) + 1))[:size], "little")


def encode_png(width, height, rgba):
    """A PNG whose rows are stored as the difference to the one above (small, and quick)."""
    size, stride = len(rgba), width * 4
    high = lanes(b"\x80", size)
    low = high ^ lanes(b"\xff", size)
    here = int.from_bytes(rgba, "little")
    above = int.from_bytes(bytes(stride) + rgba[:-stride], "little")
    # Subtraction in every byte at once, without borrowing from the next one.
    delta = ((here | high) - (above & low)) ^ ((here ^ above ^ high) & high)
    delta = delta.to_bytes(size, "little")
    raw = b"".join(b"\x02" + delta[at:at + stride] for at in range(0, size, stride))
    out = [SIGNATURE]
    for kind, body in ((b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)),
                       (b"IDAT", zlib.compress(raw, 6)), (b"IEND", b"")):
        out.append(struct.pack(">I", len(body)) + kind + body)
        out.append(struct.pack(">I", zlib.crc32(kind + body)))
    return b"".join(out)


def halve(width, height, rgba):
    """Half the size, every pixel the mean of four."""
    def mean(a, b):
        one, other = int.from_bytes(a, "little"), int.from_bytes(b, "little")
        odd = lanes(b"\xfe", len(a))
        return ((one & other) + (((one ^ other) & odd) >> 1)).to_bytes(len(a), "little")

    if width < 2 or height < 2:
        return width, height, rgba
    stride = width * 4
    rows = [rgba[at:at + stride] for at in range(0, (height // 2) * 2 * stride, stride)]
    merged = mean(b"".join(rows[0::2]), b"".join(rows[1::2]))
    if width % 2:
        merged = b"".join(merged[at:at + stride - 4] for at in range(0, len(merged), stride))
    pixels = memoryview(merged).cast("I")
    return width // 2, height // 2, mean(pixels[0::2].tobytes(), pixels[1::2].tobytes())


# ---- the comparison ---------------------------------------------------------------


def changed_pixels(before, after, tolerance):
    """One byte per pixel: 1 where a channel moved by more than `tolerance`."""
    size = len(before)
    odd = lanes(b"\xff\x00", size)
    # Every channel in 16 bits: 512 + (a - b) + 255 - tolerance has both of the bits
    # 8 and 9 set exactly when a - b is above the tolerance, and never borrows.
    bias = lanes((512 + 255 - tolerance).to_bytes(2, "little"), size)
    ones = lanes(b"\x01\x00", size)
    a, b = int.from_bytes(before, "little"), int.from_bytes(after, "little")
    hit = 0
    for shift in (0, 8):
        x, y = (a >> shift) & odd, (b >> shift) & odd
        for up, down in ((x, y), (y, x)):
            lane = up + bias - down
            hit |= (lane >> 8) & (lane >> 9) & ones
    hit |= hit >> 16
    return hit.to_bytes(size, "little")[::4]


def bounds(mask, width, height):
    """The smallest rectangle around the changed pixels: x, y, width, height."""
    top = mask.find(1) // width
    bottom = mask.rfind(1) // width
    left, right = width, 0
    for row in range(top, bottom + 1):
        line = mask[row * width:(row + 1) * width]
        first = line.find(1)
        if first >= 0:
            left, right = min(left, first), max(right, line.rfind(1))
    return left, top, right - left + 1, bottom - top + 1


def highlight(rgba, mask):
    """The picture darkened, with the changed pixels in one bright colour."""
    size = len(rgba)
    spread = bytearray(size)
    spread[0::4] = mask
    chosen = int.from_bytes(spread, "little") * 0xFFFFFFFF
    dark = int.from_bytes(rgba.translate(bytes(value * 3 // 10 for value in range(256))), "little")
    dark |= lanes(b"\x00\x00\x00\xff", size)
    mixed = dark ^ ((dark ^ lanes(bytes(HIGHLIGHT), size)) & chosen)
    return mixed.to_bytes(size, "little")


def compare_files(before, after, tolerance):
    """The result for one name; either path may be None. No picture is drawn yet."""
    result = {"status": SAME, "note": "", "before": before, "after": after}
    try:
        old = Path(before).read_bytes() if before else None
        new = Path(after).read_bytes() if after else None
        if old is None or new is None:
            decode_png(old or new or b"")
            result["status"] = ADDED if old is None else REMOVED
            return result
        if old == new:
            read_chunks(old)
            return result
        old_width, old_height, old = decode_png(old)
        new_width, new_height, new = decode_png(new)
    except (OSError, PictureError) as error:
        result.update(status=ERROR, note=str(error))
        return result
    if (old_width, old_height) != (new_width, new_height):
        result.update(status=CHANGED,
                      note=f"size {old_width}x{old_height} to {new_width}x{new_height}")
        return result
    if old == new:
        return result
    mask = changed_pixels(old, new, tolerance)
    count = mask.count(1)
    if count == 0:
        result["note"] = f"differs by at most {tolerance} of 255"
        return result
    result.update(status=CHANGED, box=bounds(mask, new_width, new_height),
                  size=(new_width, new_height),
                  note=f"{count:,} pixels ({100 * count / len(mask):.2f}%)")
    return result


def draw(result, tolerance, half):
    """The pictures the page shows for one result, as data addresses."""
    def address(picture):
        if half:
            picture = halve(*picture)
        return "data:image/png;base64," + base64.b64encode(encode_png(*picture)).decode()

    pictures = {}
    loaded = {}
    for side in ("before", "after"):
        if result[side]:
            try:
                loaded[side] = decode_png(Path(result[side]).read_bytes())
                pictures[side] = address(loaded[side])
            except (OSError, PictureError):
                pass
    if "box" in result and len(loaded) == 2:
        width, height, new = loaded["after"]
        mask = changed_pixels(loaded["before"][2], new, tolerance)
        pictures["difference"] = address((width, height, highlight(new, mask)))
    return pictures


def compare_folders(before, after, tolerance=TOLERANCE, jobs=1):
    """name -> result, in the order of the names, with the pictures to show."""
    old = {path.name: str(path) for path in Path(before).glob("*.png")}
    new = {path.name: str(path) for path in Path(after).glob("*.png")}
    for folder, found in ((before, old), (after, new)):
        if not found:
            raise PictureError(f"no pictures in {folder}")
    names = sorted(old.keys() | new.keys())
    pairs = [(old.get(name), new.get(name)) for name in names]

    def run(mapper):
        results = list(mapper(compare_files, *zip(*pairs), [tolerance] * len(pairs)))
        shown = [result for result in results if result["status"] != SAME]
        half = len(shown) > FULL_SIZE_LIMIT
        drawn = mapper(draw, shown, [tolerance] * len(shown), [half] * len(shown))
        for result, pictures in zip(shown, drawn):
            result["pictures"] = pictures
        return dict(zip(names, results))

    if jobs == 1:
        return run(map)
    with ProcessPoolExecutor(jobs) as pool:
        return run(pool.map)


# ---- the report ---------------------------------------------------------------------

STYLE = """
:root { color-scheme: light dark; }
body { font: 15px/1.5 system-ui, sans-serif; margin: 2rem; }
h1 { font-size: 1.5rem; margin: 0; } h2 { font-size: 1.1rem; margin: 2rem 0 .5rem; }
.row { display: grid; grid-template-columns: repeat(3, 1fr); gap: .75rem; }
figure { margin: 0; } figcaption { font-size: .85rem; opacity: .75; }
.shot { position: relative; cursor: zoom-in; } .shot img { width: 100%; display: block; }
.shot i { position: absolute; outline: 2px solid #ff00c8; outline-offset: 3px; }
.row.full { grid-template-columns: 1fr; } .row.full .shot { cursor: zoom-out; }
.tag { font-size: .8rem; font-weight: 600; padding: .1rem .5rem; border-radius: 1rem;
  background: #8884; } .error { background: #c62828; color: #fff; }
"""
SCRIPT = """
document.addEventListener('click', event => {
  const shot = event.target.closest('.shot');
  if (shot) { shot.closest('.row').classList.toggle('full'); shot.scrollIntoView({block: 'nearest'}); }
});
"""


def headline(results):
    counts = {status: sum(r["status"] == status for r in results.values())
              for status in (CHANGED, ADDED, REMOVED, ERROR, SAME)}
    counts["unreadable"] = counts.pop(ERROR)
    counts["unchanged"] = counts.pop(SAME)
    return ", ".join(f"{count} {name}" for name, count in counts.items()
                     if count or name in (CHANGED, "unchanged"))


def write_html(results, title, note):
    out = ["<!doctype html><html lang=en><meta charset=utf-8>",
           "<meta name=viewport content='width=device-width'>",
           f"<title>{html.escape(title)}</title><style>{STYLE}</style>",
           f"<h1>{html.escape(title)}</h1><p>{html.escape(headline(results))}</p>"]
    if note:
        out.append(f"<p>{html.escape(note)}</p>")
    for name, result in results.items():
        if result["status"] == SAME:
            continue
        shown = html.escape(name.removesuffix(".png"))
        out.append(f"<h2 id='{shown}'>{shown} <span class='tag {result['status']}'>"
                   f"{result['status']}</span></h2><p>{html.escape(result['note'])}</p>"
                   "<div class=row>")
        box = ""
        if "box" in result:
            (x, y, w, h), (width, height) = result["box"], result["size"]
            box = (f"<i style='left:{100 * x / width:.3f}%;top:{100 * y / height:.3f}%;"
                   f"width:{100 * w / width:.3f}%;height:{100 * h / height:.3f}%'></i>")
        for side, picture in result["pictures"].items():
            out.append(f"<figure><figcaption>{side}</figcaption><div class=shot>"
                       f"<img alt='{shown}, {side}' src='{picture}'>{box}</div></figure>")
        out.append("</div>")
    same = [(name, r["note"]) for name, r in results.items() if r["status"] == SAME]
    out.append(f"<h2>Unchanged</h2><details><summary>{len(same)} pictures</summary><ul>")
    out += [f"<li>{html.escape(name + (f' ({text})' if text else ''))}" for name, text in same]
    out.append(f"</ul></details><script>{SCRIPT}</script></html>\n")
    return "\n".join(out)


def write_summary(results, title, note):
    lines = [f"### {title}", "", headline(results), ""]
    if note:
        lines += [note, ""]
    shown = [(name, r) for name, r in results.items() if r["status"] != SAME]
    if shown:
        lines += ["| Picture | Result | Difference |", "| --- | --- | --- |"]
        lines += [f"| {name.removesuffix('.png')} | {r['status']} | {r['note']} |"
                  for name, r in shown]
    return "\n".join(lines) + "\n"


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    parser.add_argument("report", type=Path)
    parser.add_argument("--tolerance", type=int, default=TOLERANCE, choices=range(0, 65),
                        metavar="N", help=f"channel difference that is ignored ({TOLERANCE})")
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1),
                        help="processes to compare with (each needs about 150 MB)")
    parser.add_argument("--title", default="Interface pictures")
    parser.add_argument("--note", default="", help="a sentence for the top of the report")
    options = parser.parse_args(arguments)
    try:
        results = compare_folders(options.before, options.after, options.tolerance,
                                  max(1, options.jobs))
        options.report.mkdir(parents=True, exist_ok=True)
        page = options.report / "index.html"
        page.write_text(write_html(results, options.title, options.note), encoding="utf-8")
        summary = write_summary(results, options.title, options.note)
        (options.report / "summary.md").write_text(summary, encoding="utf-8")
    except (OSError, PictureError) as error:
        print(f"compare-snapshots: {error}", file=sys.stderr)
        return 2
    for name, result in results.items():
        if result["status"] != SAME:
            print(f"{result['status']:8} {name}  {result['note']}")
    print(f"{headline(results)}\nreport: {page}")
    statuses = {result["status"] for result in results.values()}
    return 2 if ERROR in statuses else 0 if statuses == {SAME} else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as error:  # an uncaught one would exit with 1: "pictures changed"
        print(f"compare-snapshots: {type(error).__name__}: {error}", file=sys.stderr)
        sys.exit(2)
