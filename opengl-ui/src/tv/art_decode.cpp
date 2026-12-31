// ProsperoTV - Pictures decoded to the size their place shows, within fixed memory.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/art_decode.hpp"
#include "tv/workers.hpp"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <csetjmp>
#include <cstdio>
#include <memory>
#include <utility>
#include <vector>
// clang-format off
#include <jpeglib.h>
#include <jerror.h>
// clang-format on
#include <png.h>

namespace ptv
{
namespace
{
// Rows in, in order, to a smaller picture. Each output pixel is the area average of the
// source it covers, edge pixels weighted by the part they cover, in premultiplied alpha and
// rounded. Weights are whole numbers: a pixel spans `from` units across a picture `to` wide.
// Only two output rows are summed at a time.
class BoxRows
{
  public:
    BoxRows(int from_width, int from_height, int width, int height)
        : from_width_(from_width), from_height_(from_height), width_(width), height_(height),
          columns_(std::size_t(from_width)), sums_(std::size_t(width) * 8)
    {
        assert(width >= 1 && height >= 1 && width <= from_width && height <= from_height);
        assert(from_width <= kArtMaxSide && from_height <= kArtMaxSide);
        for (int sx = 0; sx < from_width; ++sx)
        {
            const std::int64_t begin = std::int64_t(sx) * width;
            const int x = int(begin / from_width);
            const auto first = unsigned(
                std::min<std::int64_t>((x + 1) * std::int64_t(from_width), begin + width) - begin);
            columns_[std::size_t(sx)] = {std::uint16_t(x), first};
        }
        out_.width = width;
        out_.height = height;
        out_.rgba.resize(std::size_t(width) * height * 4);
    }
    std::size_t bytes() const
    {
        return out_.rgba.size() + columns_.size() * sizeof(Column) + sums_.size() * 8;
    }
    // `channels` 3 (opaque) or 4 (straight alpha).
    void add(const std::uint8_t *row, int channels)
    {
        if (y_ >= height_)
            return;
        // This row's share of the current output row; the rest goes to the next.
        const std::int64_t begin = std::int64_t(row_) * height_;
        const std::int64_t end = (y_ + 1) * std::int64_t(from_height_);
        const auto here = std::uint64_t(std::min<std::int64_t>(end, begin + height_) - begin);
        const auto next = std::uint64_t(height_) - here;
        auto *current = sums_.data(), *below = sums_.data() + std::size_t(width_) * 4;
        for (const auto &column : columns_)
        {
            const std::uint64_t a = channels == 4 ? row[3] : 255u;
            const std::uint64_t v[4] = {row[0] * a, row[1] * a, row[2] * a, a};
            const std::uint64_t left = column.first, right = std::uint64_t(width_) - left;
            auto *at = current + std::size_t(column.x) * 4;
            auto *under = below + std::size_t(column.x) * 4;
            const bool spill = right != 0 && column.x + 1 < width_;
            for (int c = 0; c < 4; ++c)
            {
                at[c] += v[c] * left * here;
                under[c] += v[c] * left * next;
                if (spill)
                {
                    at[4 + c] += v[c] * right * here;
                    under[4 + c] += v[c] * right * next;
                }
            }
            row += channels;
        }
        ++row_;
        if (std::int64_t(row_) * height_ < end)
            return;
        // Every output pixel covers from_width x from_height units.
        const auto area = std::uint64_t(from_width_) * std::uint64_t(from_height_);
        auto *p = out_.rgba.data() + std::size_t(y_) * width_ * 4;
        for (int x = 0; x < width_; ++x, p += 4)
        {
            const auto *sum = current + std::size_t(x) * 4;
            for (int c = 0; c < 3; ++c)
                p[c] = sum[3] == 0 ? 0 : std::uint8_t((sum[c] + sum[3] / 2) / sum[3]);
            p[3] = std::uint8_t((sum[3] + area / 2) / area);
        }
        std::copy(below, below + std::size_t(width_) * 4, current);
        std::fill(below, below + std::size_t(width_) * 4, 0);
        ++y_;
    }
    bool done() const
    {
        return y_ == height_;
    }
    ImagePixels take()
    {
        return std::move(out_);
    }

  private:
    struct Column
    {
        std::uint16_t x; // the output column it starts in
        unsigned first;  // its units there; the rest are in x + 1
    };
    int from_width_, from_height_, width_, height_;
    int y_ = 0, row_ = 0;
    std::vector<Column> columns_;
    std::vector<std::uint64_t> sums_; // two output rows: this one, and the one below
    ImagePixels out_;
};

// The coefficient buffer a multi-scan JPEG needs, as libjpeg sizes it (jdcoefct.c).
std::size_t coefficient_bytes(const jpeg_decompress_struct &decoder)
{
    std::size_t total = 0;
    for (int i = 0; i < decoder.num_components; ++i)
    {
        const auto &component = decoder.comp_info[i];
        const auto up = [](std::size_t value, std::size_t step)
        { return step == 0 ? value : (value + step - 1) / step * step; };
        total += up(component.width_in_blocks, std::size_t(component.h_samp_factor)) *
                 up(component.height_in_blocks, std::size_t(component.v_samp_factor)) *
                 sizeof(JBLOCK);
    }
    return total;
}

// The art jobs' one multi-scan turn, first come first served; a cancelled job leaves the queue.
CacheGate &multi_scan_turn()
{
    static CacheGate gate;
    return gate;
}
constexpr char kTurn[] = "art multi-scan turn";
std::atomic<std::uint64_t> g_decodes{0}; // ids for the checkpoints

enum class Stop : std::uint8_t
{
    error,
    scans,
    cancelled,
};
struct JpegError
{
    jpeg_error_mgr base;
    std::jmp_buf jump;
    Stop stop = Stop::error;
};
struct Progress
{
    jpeg_progress_mgr base;
    const DecodeControl *control;
};
void jpeg_error(j_common_ptr decoder)
{
    auto *error = reinterpret_cast<JpegError *>(decoder->err);
    std::longjmp(error->jump, 1);
}
// The first warning (corrupt data) ends the decode: nothing half-decoded is shown. Stray
// bytes before a marker are common and harmless.
void jpeg_message(j_common_ptr decoder, int level)
{
    if (level < 0 && decoder->err->msg_code != JWRN_EXTRANEOUS_DATA)
        jpeg_error(decoder);
}
void jpeg_quiet(j_common_ptr)
{
}
// Between scans and rows: too many scans, or the job let go.
void jpeg_progress(j_common_ptr common)
{
    auto *progress = reinterpret_cast<Progress *>(common->progress);
    auto *error = reinterpret_cast<JpegError *>(common->err);
    if (progress->control->cancelled && progress->control->cancelled())
        error->stop = Stop::cancelled;
    else if (reinterpret_cast<j_decompress_ptr>(common)->input_scan_number > kArtMaxScans)
        error->stop = Stop::scans;
    else
        return;
    jpeg_error(common);
}

FetchClass decode_jpeg(std::span<const std::uint8_t> bytes, ArtBox box, ImagePixels *out,
                       DecodeStats *stats, const DecodeControl &control)
{
    // Everything libjpeg's longjmp may skip lives here, on the heap, outside the setjmp frame:
    // no destructor is skipped, and no local changes after setjmp.
    struct State
    {
        jpeg_decompress_struct decoder{};
        JpegError error{};
        Progress progress{};
        std::unique_ptr<CacheTurn> turn;
        std::vector<std::uint8_t> row;
        std::unique_ptr<BoxRows> scaled;
    };
    auto state = std::make_unique<State>();
    auto &decoder = state->decoder;
    auto &error = state->error;
    decoder.err = jpeg_std_error(&error.base);
    error.base.error_exit = jpeg_error;
    error.base.emit_message = jpeg_message;
    error.base.output_message = jpeg_quiet;
    state->progress.base.progress_monitor = jpeg_progress;
    state->progress.control = &control;
    if (setjmp(error.jump))
    {
        const int code = error.base.msg_code;
        jpeg_destroy_decompress(&decoder);
        if (error.stop == Stop::cancelled)
            return FetchClass::cancelled;
        if (error.stop == Stop::error &&
            (code == JERR_OUT_OF_MEMORY || code == JERR_NO_BACKING_STORE))
            return FetchClass::too_large;
        return FetchClass::decode_failed;
    }
    jpeg_create_decompress(&decoder);
    decoder.progress = &state->progress.base;
    // The console's libjpeg must be built with jmemnobs (no backing store), as on the host:
    // past this, it fails instead of spilling to a temporary file.
    decoder.mem->max_memory_to_use = static_cast<long>(control.jpeg_memory);
    jpeg_mem_src(&decoder, bytes.data(), static_cast<unsigned long>(bytes.size()));
    if (jpeg_read_header(&decoder, TRUE) != JPEG_HEADER_OK)
    {
        jpeg_destroy_decompress(&decoder);
        return FetchClass::decode_failed;
    }
    const int width = int(decoder.image_width), height = int(decoder.image_height);
    const bool multi = jpeg_has_multiple_scans(&decoder) != 0;
    stats->source_width = width;
    stats->source_height = height;
    stats->multi_scan = multi;
    stats->coefficient_bytes = multi ? coefficient_bytes(decoder) : 0;
    if (width <= 0 || height <= 0)
    {
        jpeg_destroy_decompress(&decoder);
        return FetchClass::decode_failed;
    }
    if (width > kArtMaxSide || height > kArtMaxSide ||
        stats->coefficient_bytes > control.coefficient_bytes)
    {
        jpeg_destroy_decompress(&decoder);
        return FetchClass::too_large;
    }
    // A multi-scan picture keeps every coefficient until its last scan: one at a time.
    const std::uint64_t id = ++g_decodes;
    if (multi)
    {
        jobs::checkpoint("art", "decode.turn", id);
        jobs::blocking(jobs::Block::wait_turn, kTurn);
        const auto cancelled = [&control] { return control.cancelled && control.cancelled(); };
        state->turn = std::make_unique<CacheTurn>(&multi_scan_turn(), kTurn, cancelled);
        if (!*state->turn)
        {
            jpeg_destroy_decompress(&decoder);
            return FetchClass::cancelled;
        }
        jobs::checkpoint("art", "decode.multi_scan", id);
    }
    const auto fit = fit_box(width, height, box);
    decoder.scale_num = unsigned(jpeg_eighths(width, height, fit));
    decoder.scale_denom = 8;
    decoder.out_color_space = JCS_RGB;
    jpeg_start_decompress(&decoder);
    const int decoded_width = int(decoder.output_width),
              decoded_height = int(decoder.output_height);
    stats->eighths = int(decoder.scale_num);
    stats->decoded_width = decoded_width;
    stats->decoded_height = decoded_height;
    if (decoder.output_components != 3 || decoded_width < fit.width ||
        decoded_height < fit.height || decoded_width > kArtMaxSide || decoded_height > kArtMaxSide)
    {
        jpeg_destroy_decompress(&decoder);
        return FetchClass::decode_failed;
    }
    // Bounded by the caps above (a few MiB at most): a failed allocation here means the heap
    // itself is gone, and aborts as anywhere else (no exceptions).
    state->row.resize(std::size_t(decoded_width) * 3);
    state->scaled = std::make_unique<BoxRows>(decoded_width, decoded_height, fit.width, fit.height);
    stats->row_bytes = state->row.size();
    stats->buffer_bytes = state->row.size() + state->scaled->bytes();
    while (decoder.output_scanline < decoder.output_height)
    {
        JSAMPROW rows[] = {state->row.data()};
        if (jpeg_read_scanlines(&decoder, rows, 1) != 1)
        {
            jpeg_destroy_decompress(&decoder);
            return FetchClass::decode_failed;
        }
        ++stats->rows;
        state->scaled->add(state->row.data(), 3);
    }
    const bool ok = jpeg_finish_decompress(&decoder) != 0 && error.base.num_warnings == 0 &&
                    state->scaled->done();
    jpeg_destroy_decompress(&decoder);
    if (multi)
        jobs::checkpoint("art", "decode.done", id);
    if (!ok)
        return FetchClass::decode_failed;
    *out = state->scaled->take();
    return FetchClass::ok;
}

// The chunks libpng would inflate before any pixel: compressed text and colour profiles can
// each unpack to megabytes from a few bytes. Uncompressed text counts only as a chunk. Within
// the limits, true.
bool png_chunks_fit(std::span<const std::uint8_t> bytes)
{
    const auto be32 = [&](std::size_t at)
    {
        return std::uint32_t(bytes[at]) << 24 | std::uint32_t(bytes[at + 1]) << 16 |
               std::uint32_t(bytes[at + 2]) << 8 | std::uint32_t(bytes[at + 3]);
    };
    std::size_t text = 0, ancillary = 0;
    for (std::size_t at = 8; at + 8 <= bytes.size();)
    {
        const std::size_t length = be32(at);
        const auto *type = &bytes[at + 4];
        const auto is = [type](const char *name) { return std::equal(type, type + 4, name); };
        if (is("IEND") || length > bytes.size() - at - 8)
            break; // the end, or cut short: libpng says so
        const auto data = bytes.subspan(at + 8, length);
        if (is("zTXt"))
            text += length;
        if (is("iTXt"))
        {
            // keyword, 0, then the compression flag; malformed counts as compressed.
            const auto keyword = std::find(data.begin(), data.end(), std::uint8_t(0));
            if (keyword == data.end() || keyword + 1 == data.end() || keyword[1] != 0)
                text += length;
        }
        if (text > kArtPngTextBytes || (is("iCCP") && length > kArtPngChunkBytes))
            return false;
        if ((type[0] & 0x20) != 0 && ++ancillary > kArtPngAncillaryChunks)
            return false;
        at += 12 + length;
    }
    return true;
}

FetchClass decode_png(std::span<const std::uint8_t> bytes, ArtBox box, ImagePixels *out,
                      DecodeStats *stats)
{
    if (!png_chunks_fit(bytes))
        return FetchClass::decode_failed;
    png_image png{};
    png.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&png, bytes.data(), bytes.size()))
    {
        png_image_free(&png);
        return FetchClass::decode_failed;
    }
    const int width = int(png.width), height = int(png.height);
    stats->source_width = width;
    stats->source_height = height;
    if (width <= 0 || height <= 0)
    {
        png_image_free(&png);
        return FetchClass::decode_failed;
    }
    if (width > kArtPngMaxSide || height > kArtPngMaxSide)
    {
        png_image_free(&png);
        return FetchClass::too_large;
    }
    png.format = PNG_FORMAT_RGBA;
    const auto fit = fit_box(width, height, box);
    BoxRows scaled(width, height, fit.width, fit.height);
    {
        // The full picture lives only until it is scaled; at most 4 MiB (1024 x 1024).
        std::vector<std::uint8_t> full(PNG_IMAGE_SIZE(png));
        stats->decoded_width = width;
        stats->decoded_height = height;
        stats->buffer_bytes = full.size() + scaled.bytes();
        const bool ok = png_image_finish_read(&png, nullptr, full.data(), 0, nullptr) != 0;
        png_image_free(&png);
        if (!ok)
            return FetchClass::decode_failed;
        for (int y = 0; y < height; ++y)
            scaled.add(full.data() + std::size_t(y) * width * 4, 4);
        stats->rows = height;
    }
    *out = scaled.take();
    return FetchClass::ok;
}

float luminance(const std::uint8_t *p)
{
    return (0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2]) / 255.0f;
}
bool odd_ratio(int width, int height, ArtBox box)
{
    const double ratio = double(width) * box.height / (double(height) * box.width);
    return std::max(ratio, 1.0 / ratio) > 1.08;
}
ImagePixels small_copy(const ImagePixels &from)
{
    const auto fit = fit_box(from.width, from.height, kArtSmallBox);
    return box_downscale(from, fit.width, fit.height);
}
// The mean of the most common dark colour (8 levels a channel); with nothing dark, the
// picture's mean, darkened.
std::uint32_t dark_tone(const ImagePixels &pixels)
{
    struct Bin
    {
        std::uint32_t count = 0;
        std::uint64_t sum[3]{};
    };
    std::vector<Bin> bins(512);
    Bin all;
    for (std::size_t i = 0; i + 3 < pixels.rgba.size(); i += 4)
    {
        const auto *p = &pixels.rgba[i];
        if (p[3] < 128)
            continue;
        auto add = [p](Bin &bin)
        {
            ++bin.count;
            for (int c = 0; c < 3; ++c)
                bin.sum[c] += p[c];
        };
        add(all);
        if (luminance(p) < 0.35f)
            add(bins[std::size_t((p[0] >> 5) << 6 | (p[1] >> 5) << 3 | (p[2] >> 5))]);
    }
    const auto best = std::max_element(bins.begin(), bins.end(), [](const Bin &a, const Bin &b)
                                       { return a.count < b.count; });
    const bool dark = best->count > 0;
    const Bin &bin = dark ? *best : all;
    if (bin.count == 0)
        return 0;
    std::uint32_t tone = 0;
    for (int c = 0; c < 3; ++c)
        tone = tone << 8 | std::uint32_t(bin.sum[c] / bin.count * (dark ? 10 : 3) / 10);
    return tone;
}
ArtFacts facts_of(const ImagePixels &pixels, ArtRole role, const DecodeStats &stats)
{
    ArtFacts facts;
    facts.source_width = stats.source_width;
    facts.source_height = stats.source_height;
    std::size_t opaque = 0;
    double ink = 0, alpha = 0;
    for (std::size_t i = 0; i + 3 < pixels.rgba.size(); i += 4)
    {
        const auto *p = &pixels.rgba[i];
        opaque += p[3] >= 250;
        ink += double(luminance(p)) * p[3];
        alpha += p[3];
    }
    const std::size_t count = pixels.rgba.size() / 4;
    facts.cover = count == 0 ? 0 : float(double(opaque) / double(count));
    facts.ink_luminance = alpha == 0 ? 0 : float(ink / alpha);
    facts.plate = facts.cover >= 0.99f         ? ArtPlate::opaque
                  : facts.ink_luminance < 0.5f ? ArtPlate::light
                                               : ArtPlate::dark;
    if (role == ArtRole::poster)
        facts.dark_tone = dark_tone(pixels);
    facts.low_res =
        (role == ArtRole::poster && stats.source_width < 180) ||
        ((role == ArtRole::still || role == ArtRole::still_header) && stats.source_width < 240);
    return facts;
}
} // namespace

ArtBox art_box(ArtRole role)
{
    switch (role)
    {
    case ArtRole::poster:
        return {300, 450};
    case ArtRole::still:
        return {320, 180};
    case ArtRole::still_header:
        return {480, 270};
    case ArtRole::backdrop:
        return kArtSmallBox;
    case ArtRole::logo:
        break;
    }
    return {256, 256};
}

ArtBox fit_box(int width, int height, ArtBox box)
{
    if (width <= 0 || height <= 0 || box.width <= 0 || box.height <= 0)
        return {};
    if (width <= box.width && height <= box.height)
        return {width, height};
    // Whichever side meets its edge first; the other rounds down, to at least 1.
    if (std::int64_t(width) * box.height >= std::int64_t(height) * box.width)
        return {box.width, std::max(1, int(std::int64_t(height) * box.width / width))};
    return {std::max(1, int(std::int64_t(width) * box.height / height)), box.height};
}

int jpeg_eighths(int width, int height, ArtBox want)
{
    for (int m = 1; m < 8; ++m)
        if ((std::int64_t(width) * m + 7) / 8 >= want.width &&
            (std::int64_t(height) * m + 7) / 8 >= want.height)
            return m;
    return 8;
}

ImagePixels box_downscale(const ImagePixels &from, int width, int height)
{
    width = std::clamp(width, 1, std::max(1, from.width));
    height = std::clamp(height, 1, std::max(1, from.height));
    if (from.width <= 0 || from.height <= 0 || from.width > kArtMaxSide ||
        from.height > kArtMaxSide ||
        from.rgba.size() != std::size_t(from.width) * std::size_t(from.height) * 4)
        return {};
    BoxRows scaled(from.width, from.height, width, height);
    for (int y = 0; y < from.height; ++y)
        scaled.add(from.rgba.data() + std::size_t(y) * std::size_t(from.width) * 4, 4);
    return scaled.take();
}

FetchClass decode_to_box(std::span<const std::uint8_t> bytes, ArtBox box, ImagePixels *out,
                         DecodeStats *stats, const DecodeControl &control)
{
    DecodeStats own;
    stats = stats ? stats : &own;
    *stats = {};
    if (out == nullptr || bytes.size() < 8 || box.width <= 0 || box.height <= 0)
        return FetchClass::decode_failed;
    ImagePixels decoded;
    FetchClass result = FetchClass::decode_failed;
    if (png_sig_cmp(bytes.data(), 0, 8) == 0)
        result = bytes.size() > kArtOtherCap ? FetchClass::too_large
                                             : decode_png(bytes, box, &decoded, stats);
    else if (bytes[0] == 0xff && bytes[1] == 0xd8)
        result = bytes.size() > kArtJpegCap ? FetchClass::too_large
                                            : decode_jpeg(bytes, box, &decoded, stats, control);
    if (result == FetchClass::ok)
        *out = std::move(decoded);
    return result;
}

FetchClass decode_art(std::span<const std::uint8_t> bytes, ArtRole role, DecodedArt *out,
                      DecodeStats *stats, const DecodeControl &control)
{
    DecodeStats own;
    stats = stats ? stats : &own;
    if (out == nullptr)
        return FetchClass::decode_failed;
    ImagePixels pixels;
    const auto result = decode_to_box(bytes, art_box(role), &pixels, stats, control);
    if (result != FetchClass::ok)
        return result;
    return derive_art(std::move(pixels), role, stats->source_width, stats->source_height, out)
               ? FetchClass::ok
               : FetchClass::decode_failed;
}

bool derive_art(ImagePixels pixels, ArtRole role, int source_width, int source_height,
                DecodedArt *out)
{
    const auto box = art_box(role);
    if (out == nullptr || pixels.width <= 0 || pixels.height <= 0 || pixels.width > box.width ||
        pixels.height > box.height ||
        pixels.rgba.size() != std::size_t(pixels.width) * std::size_t(pixels.height) * 4)
        return false;
    DecodedArt art;
    DecodeStats stats;
    stats.source_width = source_width;
    stats.source_height = source_height;
    art.facts = facts_of(pixels, role, stats);
    const bool boxed =
        role == ArtRole::poster || role == ArtRole::still || role == ArtRole::still_header;
    if (boxed && odd_ratio(pixels.width, pixels.height, box))
        art.fill = small_copy(pixels);
    if (role == ArtRole::poster)
        art.backdrop = small_copy(pixels);
    art.pixels = std::move(pixels);
    *out = std::move(art);
    return true;
}
} // namespace ptv
