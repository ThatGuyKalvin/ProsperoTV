// ProsperoTV - Pictures decoded to the size their place shows, within fixed memory.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "tv/art_fetch.hpp"
#include "tv/art_pixels.hpp"
#include "tv/art_url.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>

namespace ptv
{
// Refused from the header, before any decode: too_large.
inline constexpr int kArtMaxSide = 4096; // any JPEG
// A progressive or multi-scan JPEG's coefficient buffer, 2 bytes a coefficient: about 6.3 MP
// greyscale, 4.2 MP at 4:2:0, 3.1 MP at 4:2:2, 2.1 MP at 4:4:4.
inline constexpr std::size_t kArtCoefficientBytes = 12u * 1024u * 1024u;
inline constexpr int kArtPngMaxSide = 1024; // PNG has no scaled decode
// libjpeg's own working memory (max_memory_to_use): the coefficients and about 1 MiB more.
// Past it, too_large.
inline constexpr std::size_t kArtJpegMemory = 13u * 1024u * 1024u;
// decode_failed: a JPEG of more scans; a PNG with more compressed text (zTXt and compressed
// iTXt, together, each inflating up to 8 MB), a larger colour profile (iCCP), in bytes, or more
// ancillary chunks.
inline constexpr int kArtMaxScans = 256;
inline constexpr std::size_t kArtPngTextBytes = 4u * 1024u;
inline constexpr std::size_t kArtPngChunkBytes = 64u * 1024u;
inline constexpr std::size_t kArtPngAncillaryChunks = 64;

// The box a picture is fitted into, aspect kept, never enlarged.
struct ArtBox
{
    int width = 0, height = 0;
};
inline constexpr ArtBox kArtSmallBox{96, 144}; // the fill and the backdrop: 96 x 144 at most
// poster 300x450, still 320x180, still header 480x270, logo 256x256, backdrop kArtSmallBox.
ArtBox art_box(ArtRole role);
// width x height fitted into `box`: contained, at most the picture's own size, at least 1x1.
ArtBox fit_box(int width, int height, ArtBox box);
// The M of the smallest M/8 (1..8) whose scaled size still covers `want` on both sides.
int jpeg_eighths(int width, int height, ArtBox want);
// An area average in premultiplied alpha, to width x height (no larger than `from`, and
// from at most kArtMaxSide a side; else empty).
ImagePixels box_downscale(const ImagePixels &from, int width, int height);

enum class ArtPlate : std::uint8_t
{
    light,  // dark ink
    dark,   // light ink
    opaque, // the picture covers its box
};
struct ArtFacts
{
    int source_width = 0, source_height = 0; // as encoded
    float cover = 0;                         // share of opaque pixels
    float ink_luminance = 0;                 // what shows, 0 to 1, by alpha
    ArtPlate plate = ArtPlate::opaque;
    std::uint32_t dark_tone = 0; // poster: its most common dark colour, 0xRRGGBB
    bool low_res = false;        // a poster under 180 wide, a still under 240
};
struct DecodedArt
{
    ImagePixels pixels;
    ImagePixels fill;     // odd ratios (over 8% off the box's): the picture in kArtSmallBox
    ImagePixels backdrop; // poster: the picture in kArtSmallBox
    ArtFacts facts;
};
// What one decode took, for tests and measurement.
struct DecodeStats
{
    int source_width = 0, source_height = 0;
    int eighths = 0;                           // JPEG: the M of M/8; 0 when not decoded
    int decoded_width = 0, decoded_height = 0; // libjpeg's output, or the PNG
    bool multi_scan = false;
    std::size_t coefficient_bytes = 0; // multi-scan: what libjpeg would hold
    int rows = 0;                      // rows decoded
    std::size_t row_bytes = 0;         // JPEG: the scanline buffer
    std::size_t buffer_bytes = 0;      // the most our own buffers held at once
};

struct DecodeControl
{
    std::function<bool()> cancelled = {}; // asked between scans and rows, and waiting a turn
    std::size_t coefficient_bytes = kArtCoefficientBytes;
    std::size_t jpeg_memory = kArtJpegMemory;
};

// JPEG (up to kArtJpegCap) or PNG (up to kArtOtherCap) into `box`. ok, too_large (bytes, a
// header cap, or libjpeg's memory), decode_failed (including the first corrupt-data warning,
// but not stray bytes before a marker) or cancelled. `out` changes only on ok. Workers only:
// one multi-scan JPEG decodes at a time, in every thread, and the others wait their turn in
// order.
FetchClass decode_to_box(std::span<const std::uint8_t> bytes, ArtBox box, ImagePixels *out,
                         DecodeStats *stats = nullptr, const DecodeControl &control = {});
// decode_to_box into the role's box, with its facts, fill and backdrop.
FetchClass decode_art(std::span<const std::uint8_t> bytes, ArtRole role, DecodedArt *out,
                      DecodeStats *stats = nullptr, const DecodeControl &control = {});
// What decode_art adds, for pixels already decoded into the role's box (kept on disk): the
// facts, fill and backdrop. False when they do not fit that box.
bool derive_art(ImagePixels pixels, ArtRole role, int source_width, int source_height,
                DecodedArt *out);
} // namespace ptv
