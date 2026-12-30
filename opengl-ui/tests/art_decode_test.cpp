// ProsperoTV - Pictures decoded to their role's size, within fixed memory.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/art_decode.hpp"
#include "host_platform.hpp"

#include <gtest/gtest.h>
#include <jpeglib.h>
#include <png.h>

#include <zlib.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace
{
using ptv::ArtRole;
using ptv::FetchClass;
using Bytes = std::vector<std::uint8_t>;

struct Jpeg
{
    int width = 64, height = 64;
    bool progressive = false;
    int h = 2, v = 2; // the luma's factors: 2 x 2 is 4:2:0, 2 x 1 4:2:2, 1 x 1 4:4:4
    std::uint8_t r = 120, g = 60, b = 30;
    bool grey = false;
    bool noise = false;
    const std::vector<jpeg_scan_info> *scans = nullptr;
};
Bytes jpeg(const Jpeg &spec)
{
    jpeg_compress_struct encoder{};
    jpeg_error_mgr error{};
    encoder.err = jpeg_std_error(&error);
    jpeg_create_compress(&encoder);
    unsigned char *memory = nullptr;
    unsigned long size = 0;
    jpeg_mem_dest(&encoder, &memory, &size);
    encoder.image_width = unsigned(spec.width);
    encoder.image_height = unsigned(spec.height);
    const int channels = spec.grey ? 1 : 3;
    encoder.input_components = channels;
    encoder.in_color_space = spec.grey ? JCS_GRAYSCALE : JCS_RGB;
    jpeg_set_defaults(&encoder);
    encoder.comp_info[0].h_samp_factor = spec.grey ? 1 : spec.h;
    encoder.comp_info[0].v_samp_factor = spec.grey ? 1 : spec.v;
    if (spec.progressive)
        jpeg_simple_progression(&encoder);
    if (spec.scans)
    {
        encoder.scan_info = spec.scans->data();
        encoder.num_scans = int(spec.scans->size());
    }
    jpeg_start_compress(&encoder, TRUE);
    std::vector<unsigned char> row(std::size_t(spec.width) * channels);
    std::uint32_t seed = 1;
    while (encoder.next_scanline < encoder.image_height)
    {
        for (int x = 0; x < spec.width; ++x)
        {
            const std::uint8_t colour[] = {spec.r, spec.g, spec.b};
            for (int c = 0; c < channels; ++c)
            {
                seed = seed * 1664525u + 1013904223u;
                row[std::size_t(x) * channels + c] =
                    spec.noise ? std::uint8_t(seed >> 24) : colour[c];
            }
        }
        JSAMPROW rows[] = {row.data()};
        jpeg_write_scanlines(&encoder, rows, 1);
    }
    jpeg_finish_compress(&encoder);
    Bytes bytes(memory, memory + size);
    std::free(memory);
    jpeg_destroy_compress(&encoder);
    return bytes;
}
// A small JPEG whose frame header claims width x height: refused or not from the header alone.
Bytes claiming(int width, int height, bool progressive, int h = 2, int v = 2)
{
    auto bytes = jpeg({.width = 16, .height = 16, .progressive = progressive, .h = h, .v = v});
    for (std::size_t i = 0; i + 9 < bytes.size(); ++i)
        if (bytes[i] == 0xff && (bytes[i + 1] == 0xc0 || bytes[i + 1] == 0xc2))
        {
            bytes[i + 5] = std::uint8_t(height >> 8);
            bytes[i + 6] = std::uint8_t(height);
            bytes[i + 7] = std::uint8_t(width >> 8);
            bytes[i + 8] = std::uint8_t(width);
            return bytes;
        }
    ADD_FAILURE() << "no frame header";
    return bytes;
}
// RGBA pixels, row by row.
Bytes png(int width, int height, const std::vector<std::uint8_t> &rgba)
{
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    image.width = unsigned(width);
    image.height = unsigned(height);
    image.format = PNG_FORMAT_RGBA;
    png_alloc_size_t size = 0;
    EXPECT_NE(png_image_write_to_memory(&image, nullptr, &size, 0, rgba.data(), 0, nullptr), 0);
    Bytes bytes(size);
    EXPECT_NE(png_image_write_to_memory(&image, bytes.data(), &size, 0, rgba.data(), 0, nullptr),
              0);
    bytes.resize(size);
    png_image_free(&image);
    return bytes;
}
Bytes png_filled(int width, int height, std::uint8_t r, std::uint8_t g, std::uint8_t b,
                 std::uint8_t a)
{
    std::vector<std::uint8_t> rgba(std::size_t(width) * height * 4);
    for (std::size_t i = 0; i < rgba.size(); i += 4)
    {
        rgba[i] = r;
        rgba[i + 1] = g;
        rgba[i + 2] = b;
        rgba[i + 3] = a;
    }
    return png(width, height, rgba);
}
} // namespace

TEST(Decode, HugeBaselineIsRefusedFromTheHeader)
{
    ptv::ImagePixels pixels;
    ptv::DecodeStats stats;
    EXPECT_EQ(ptv::decode_to_box(claiming(8000, 8000, false), ptv::art_box(ArtRole::poster),
                                 &pixels, &stats),
              FetchClass::too_large);
    EXPECT_EQ(stats.source_width, 8000);
    EXPECT_FALSE(stats.multi_scan);
    // Refused before libjpeg starts, and before any buffer of ours.
    EXPECT_EQ(stats.eighths, 0);
    EXPECT_EQ(stats.buffer_bytes, 0u);
    EXPECT_TRUE(pixels.rgba.empty());
    EXPECT_EQ(ptv::decode_to_box(claiming(4097, 16, false), ptv::art_box(ArtRole::poster), &pixels),
              FetchClass::too_large);
    EXPECT_EQ(ptv::decode_to_box(claiming(16, 4097, false), ptv::art_box(ArtRole::poster), &pixels),
              FetchClass::too_large);
    // At the cap the header passes: this one's made-up data then fails as data.
    EXPECT_EQ(ptv::decode_to_box(claiming(4096, 4096, false), ptv::art_box(ArtRole::poster),
                                 &pixels, &stats),
              FetchClass::decode_failed);
    EXPECT_EQ(stats.eighths, 1);
    EXPECT_EQ(ptv::decode_to_box(jpeg({.width = 4096, .height = 32}),
                                 ptv::art_box(ArtRole::still), &pixels),
              FetchClass::ok);
}

TEST(Decode, ABig3840BaselineDecodesAtOneEighth)
{
    ptv::DecodedArt art;
    ptv::DecodeStats stats;
    ASSERT_EQ(ptv::decode_art(jpeg({.width = 3840, .height = 2160}), ArtRole::still_header, &art,
                              &stats),
              FetchClass::ok);
    EXPECT_EQ(stats.eighths, 1);
    EXPECT_EQ(stats.decoded_width, 480);
    EXPECT_EQ(stats.decoded_height, 270);
    EXPECT_EQ(art.pixels.width, 480);
    EXPECT_EQ(art.pixels.height, 270);
    EXPECT_EQ(art.facts.source_width, 3840);
    EXPECT_FALSE(art.facts.low_res);
    // The scanline buffer is the scaled width, never the picture's.
    EXPECT_EQ(stats.row_bytes, 480u * 3u);
}

TEST(Decode, TheMostReductionThatStillMeetsTheTarget)
{
    ptv::DecodedArt art;
    ptv::DecodeStats stats;
    ASSERT_EQ(ptv::decode_art(jpeg({.width = 1000, .height = 1500}), ArtRole::poster, &art, &stats),
              FetchClass::ok);
    EXPECT_EQ(stats.eighths, 3);
    EXPECT_EQ(stats.decoded_width, 375);
    EXPECT_EQ(stats.decoded_height, 563);
    EXPECT_EQ(art.pixels.width, 300);
    EXPECT_EQ(art.pixels.height, 450);
    // Both sides must still cover the target: 2/8 would make 250 x 375.
    EXPECT_EQ(ptv::jpeg_eighths(1000, 1500, {300, 450}), 3);
    EXPECT_EQ(ptv::jpeg_eighths(1000, 1500, {250, 375}), 2);
    EXPECT_EQ(ptv::jpeg_eighths(1000, 1500, {251, 375}), 3);
    EXPECT_EQ(ptv::jpeg_eighths(3840, 2160, {480, 270}), 1);
    EXPECT_EQ(ptv::jpeg_eighths(1920, 1080, {480, 270}), 2);
    EXPECT_EQ(ptv::jpeg_eighths(300, 450, {300, 450}), 8);
    // A wide picture in a tall box: the width is what limits it.
    EXPECT_EQ(ptv::fit_box(1920, 1080, ptv::art_box(ArtRole::poster)).width, 300);
    EXPECT_EQ(ptv::fit_box(1920, 1080, ptv::art_box(ArtRole::poster)).height, 168);
    EXPECT_EQ(ptv::fit_box(256, 4096, ptv::art_box(ArtRole::logo)).width, 16);
    EXPECT_EQ(ptv::fit_box(4096, 1, ptv::art_box(ArtRole::logo)).height, 1);
}

TEST(Decode, ProgressiveOverTheCapIsRefused)
{
    ptv::ImagePixels pixels;
    ptv::DecodeStats stats;
    const auto poster = ptv::art_box(ArtRole::poster);
    EXPECT_EQ(ptv::decode_to_box(claiming(3000, 2000, true), poster, &pixels, &stats),
              FetchClass::too_large);
    EXPECT_TRUE(stats.multi_scan);
    EXPECT_EQ(stats.coefficient_bytes, (376u * 250u + 2u * 188u * 125u) * 128u); // padded blocks
    EXPECT_EQ(stats.eighths, 0);
    // The same size in one scan holds no coefficients: refused only as made-up data.
    EXPECT_EQ(ptv::decode_to_box(claiming(3000, 2000, false), poster, &pixels),
              FetchClass::decode_failed);
    // 4 MP at 4:2:0 is exactly the budget, and decodes.
    ASSERT_EQ(ptv::decode_to_box(jpeg({.width = 2048, .height = 2048, .progressive = true}),
                                 poster, &pixels, &stats),
              FetchClass::ok);
    EXPECT_EQ(stats.coefficient_bytes, ptv::kArtCoefficientBytes);
    EXPECT_EQ(stats.eighths, 2);
    EXPECT_EQ(pixels.width, 300);
    EXPECT_EQ(pixels.height, 300);
    EXPECT_EQ(ptv::decode_to_box(claiming(2049, 2048, true), poster, &pixels),
              FetchClass::too_large);
    // By sampling: the last size under the budget passes the header, the next does not.
    struct Case
    {
        int under, over, h, v;
    };
    for (const auto &[under, over, h, v] : {Case{1448, 1456, 1, 1}, Case{1768, 1776, 2, 1}})
    {
        EXPECT_EQ(ptv::decode_to_box(claiming(under, under, true, h, v), poster, &pixels, &stats),
                  FetchClass::decode_failed)
            << h << "x" << v;
        EXPECT_LE(stats.coefficient_bytes, ptv::kArtCoefficientBytes);
        EXPECT_EQ(ptv::decode_to_box(claiming(over, over, true, h, v), poster, &pixels, &stats),
                  FetchClass::too_large)
            << h << "x" << v;
        EXPECT_GT(stats.coefficient_bytes, ptv::kArtCoefficientBytes);
        EXPECT_EQ(stats.eighths, 0);
    }
    ASSERT_EQ(ptv::decode_to_box(
                  jpeg({.width = 1448, .height = 1448, .progressive = true, .h = 1, .v = 1}),
                  poster, &pixels),
              FetchClass::ok);
}

TEST(Decode, ProgressiveOverTheMemoryLimitFailsCleanly)
{
    ptv::ImagePixels pixels;
    ptv::DecodeStats stats;
    // 3.2 MP is fine at 4:2:0, but 4:4:4 needs about 19 MB of coefficients: refused first.
    EXPECT_EQ(ptv::decode_to_box(
                  jpeg({.width = 1800, .height = 1800, .progressive = true, .h = 1, .v = 1}),
                  ptv::art_box(ArtRole::poster), &pixels, &stats),
              FetchClass::too_large);
    EXPECT_EQ(stats.eighths, 0);
    // Past the header, libjpeg's own limit still holds: 12 MiB of coefficients in 12 MiB.
    const ptv::DecodeControl tight{.coefficient_bytes = SIZE_MAX,
                                   .jpeg_memory = 12u * 1024u * 1024u};
    EXPECT_EQ(ptv::decode_to_box(jpeg({.width = 2048, .height = 2048, .progressive = true}),
                                 ptv::art_box(ArtRole::poster), &pixels, &stats, tight),
              FetchClass::too_large);
    EXPECT_TRUE(stats.multi_scan);
    EXPECT_TRUE(pixels.rgba.empty());
    // The turn was given back: the next one decodes.
    EXPECT_EQ(ptv::decode_to_box(jpeg({.width = 640, .height = 360, .progressive = true}),
                                 ptv::art_box(ArtRole::still), &pixels),
              FetchClass::ok);
    EXPECT_EQ(pixels.width, 320);
}

namespace
{
// The checkpoints art decodes passed, as (point, id).
std::vector<host::Pass> art_passes()
{
    std::vector<host::Pass> passes;
    for (const auto &pass : host::checkpoints_passed())
        if (pass.job == "art")
            passes.push_back(pass);
    return passes;
}
long index_of(const std::vector<host::Pass> &passes, const std::string &point, std::uint64_t id)
{
    for (std::size_t i = 0; i < passes.size(); ++i)
        if (passes[i].point == point && passes[i].id == id)
            return long(i);
    return -1;
}
template <class Done> bool wait_for(Done done)
{
    for (int wait = 0; wait < 5000 && !done(); ++wait)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return done();
}
} // namespace

TEST(Decode, OneProgressiveAtATime)
{
    host::reset();
    const auto progressive = jpeg({.width = 320, .height = 180, .progressive = true});
    const auto box = ptv::art_box(ArtRole::still);
    const auto held = host::hold({.job = "art", .point = "decode.multi_scan"});
    std::thread first(
        [&]
        {
            ptv::ImagePixels pixels;
            EXPECT_EQ(ptv::decode_to_box(progressive, box, &pixels), FetchClass::ok);
        });
    ASSERT_TRUE(wait_for([&] { return host::held(held); }));
    const auto first_id = art_passes().back().id;
    std::thread second(
        [&]
        {
            ptv::ImagePixels pixels;
            EXPECT_EQ(ptv::decode_to_box(progressive, box, &pixels), FetchClass::ok);
        });
    // A third waits its turn too, and leaves it once let go.
    std::atomic<bool> let_go{false};
    std::thread third(
        [&]
        {
            ptv::ImagePixels pixels;
            const ptv::DecodeControl control{.cancelled = [&] { return let_go.load(); }};
            EXPECT_EQ(ptv::decode_to_box(progressive, box, &pixels, nullptr, control),
                      FetchClass::cancelled);
        });
    const auto turns = [] {
        const auto passes = art_passes();
        return std::count_if(passes.begin(), passes.end(),
                             [](const host::Pass &pass) { return pass.point == "decode.turn"; });
    };
    ASSERT_TRUE(wait_for([&] { return turns() == 3; }));
    let_go = true;
    third.join();
    // A baseline picture takes no turn.
    ptv::ImagePixels pixels;
    EXPECT_EQ(ptv::decode_to_box(jpeg({.width = 320, .height = 180}), box, &pixels),
              FetchClass::ok);
    host::release(held);
    first.join();
    second.join();
    // The second entered only once the first had finished; the third never did.
    const auto passes = art_passes();
    std::vector<std::uint64_t> entered;
    for (const auto &pass : passes)
        if (pass.point == "decode.multi_scan")
            entered.push_back(pass.id);
    ASSERT_EQ(entered.size(), 2u);
    EXPECT_EQ(entered[0], first_id);
    EXPECT_LT(index_of(passes, "decode.done", first_id), index_of(passes, "decode.multi_scan", entered[1]));
    host::reset();
}

TEST(Decode, TooManyScansFailQuickly)
{
    // A valid progression of 379 scans: one DC, then each coefficient of each component in
    // two passes of successive approximation.
    std::vector<jpeg_scan_info> scans{{3, {0, 1, 2, 0}, 0, 0, 0, 0}};
    for (int component = 0; component < 3; ++component)
        for (int k = 1; k < 64; ++k)
        {
            scans.push_back({1, {component, 0, 0, 0}, k, k, 0, 1});
            scans.push_back({1, {component, 0, 0, 0}, k, k, 1, 0});
        }
    ptv::ImagePixels pixels;
    const auto box = ptv::art_box(ArtRole::still);
    EXPECT_EQ(ptv::decode_to_box(jpeg({.width = 64, .height = 64, .noise = true, .scans = &scans}),
                                 box, &pixels),
              FetchClass::decode_failed);
    // 190 scans, without the approximation, are fine.
    std::vector<jpeg_scan_info> fewer{scans.front()};
    for (int component = 0; component < 3; ++component)
        for (int k = 1; k < 64; ++k)
            fewer.push_back({1, {component, 0, 0, 0}, k, k, 0, 0});
    EXPECT_EQ(ptv::decode_to_box(jpeg({.width = 64, .height = 64, .noise = true, .scans = &fewer}),
                                 box, &pixels),
              FetchClass::ok);
    // Thousands of tiny bogus refinement scans in 4 MiB end at the first.
    auto bomb = jpeg({.width = 64, .height = 64, .progressive = true});
    bomb.resize(bomb.size() - 2);
    const std::uint8_t sos[] = {0xff, 0xda, 0x00, 0x08, 0x01, 0x01, 0x00, 0x00, 0x00, 0x10, 0x00};
    while (bomb.size() + sizeof(sos) + 2 < ptv::kArtJpegCap)
        bomb.insert(bomb.end(), std::begin(sos), std::end(sos));
    bomb.push_back(0xff);
    bomb.push_back(0xd9);
    const auto start = std::chrono::steady_clock::now();
    EXPECT_EQ(ptv::decode_to_box(bomb, box, &pixels), FetchClass::decode_failed);
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(500));
}

TEST(Decode, CorruptDataStopsAtTheFirstWarning)
{
    const auto bytes = jpeg({.width = 1024, .height = 1024, .noise = true});
    auto broken = bytes;
    // An end of image a quarter of the way in: the rest is never read.
    const auto at = broken.size() / 4;
    broken[at] = 0xff;
    broken[at + 1] = 0xd9;
    ptv::ImagePixels pixels;
    ptv::DecodeStats stats;
    EXPECT_EQ(ptv::decode_to_box(broken, {1024, 1024}, &pixels, &stats),
              FetchClass::decode_failed);
    EXPECT_GT(stats.rows, 0);
    EXPECT_LT(stats.rows, 512);
    EXPECT_TRUE(pixels.rgba.empty());
    // Garbage in the middle of the data, progressive this time.
    auto noisy = jpeg({.width = 512, .height = 512, .progressive = true, .noise = true});
    for (std::size_t i = noisy.size() / 2; i < noisy.size() / 2 + 64; ++i)
        noisy[i] = std::uint8_t(i * 37);
    EXPECT_EQ(ptv::decode_to_box(noisy, {512, 512}, &pixels), FetchClass::decode_failed);
    EXPECT_EQ(ptv::decode_to_box(bytes, {1024, 1024}, &pixels, &stats), FetchClass::ok);
    EXPECT_EQ(stats.rows, 1024);
}

TEST(Decode, StrayBytesBeforeAMarkerAreHarmless)
{
    // Three bytes between the JFIF segment and the next marker: a warning libjpeg recovers
    // from, so the picture shows. Any other warning still ends the decode (above).
    auto bytes = jpeg({.width = 64, .height = 64});
    ASSERT_EQ(bytes[2], 0xff);
    ASSERT_EQ(bytes[3], 0xe0);
    const std::size_t next = 4 + (std::size_t(bytes[4]) << 8 | bytes[5]);
    bytes.insert(bytes.begin() + long(next), {0x12, 0x34, 0x56});
    ptv::ImagePixels pixels;
    EXPECT_EQ(ptv::decode_to_box(bytes, {64, 64}, &pixels), FetchClass::ok);
    EXPECT_EQ(pixels.width, 64);
}

TEST(Decode, ACancelStopsTheDecode)
{
    ptv::ImagePixels pixels;
    ptv::DecodeStats stats;
    int asked = 0;
    const ptv::DecodeControl control{.cancelled = [&] { return ++asked > 20; }};
    EXPECT_EQ(ptv::decode_to_box(jpeg({.width = 2048, .height = 1024}), {2048, 1024}, &pixels,
                                 &stats, control),
              FetchClass::cancelled);
    EXPECT_LT(stats.rows, 100);
    asked = 0;
    EXPECT_EQ(ptv::decode_to_box(jpeg({.width = 2048, .height = 2048, .progressive = true}),
                                 ptv::art_box(ArtRole::poster), &pixels, &stats, control),
              FetchClass::cancelled);
    EXPECT_EQ(stats.rows, 0);
    EXPECT_TRUE(pixels.rgba.empty());
    // Not let go, it decodes.
    EXPECT_EQ(ptv::decode_to_box(jpeg({.width = 2048, .height = 1024}), {2048, 1024}, &pixels,
                                 &stats, {.cancelled = [] { return false; }}),
              FetchClass::ok);
}

TEST(Decode, GreyscaleDecodes)
{
    ptv::DecodedArt art;
    ptv::DecodeStats stats;
    ASSERT_EQ(ptv::decode_art(jpeg({.width = 600, .height = 900, .r = 90, .grey = true}),
                              ArtRole::poster, &art, &stats),
              FetchClass::ok);
    EXPECT_EQ(art.pixels.width, 300);
    EXPECT_EQ(art.pixels.height, 450);
    for (int c = 0; c < 3; ++c)
        EXPECT_NEAR(art.pixels.rgba[std::size_t(c)], 90, 1);
    // Greyscale coefficients are 2 bytes a pixel: 6 MP is under the budget.
    EXPECT_EQ(ptv::decode_to_box(claiming(2048, 3072, true), {300, 450}, &art.pixels, &stats),
              FetchClass::too_large);
    ASSERT_EQ(ptv::decode_to_box(
                  jpeg({.width = 2048, .height = 3072, .progressive = true, .grey = true}),
                  {300, 450}, &art.pixels, &stats),
              FetchClass::ok);
    EXPECT_EQ(stats.coefficient_bytes, 2048u * 3072u * 2u);
}

TEST(Decode, RowBufferFollowsOutputWidth)
{
    // 4096 wide at 8/8: the old fixed 1024-pixel row would overflow (ASan).
    ptv::ImagePixels pixels;
    ptv::DecodeStats stats;
    ASSERT_EQ(ptv::decode_to_box(jpeg({.width = 4096, .height = 24}), {4096, 24}, &pixels, &stats),
              FetchClass::ok);
    EXPECT_EQ(stats.eighths, 8);
    EXPECT_EQ(stats.row_bytes, 4096u * 3u);
    EXPECT_EQ(pixels.width, 4096);
    EXPECT_EQ(pixels.height, 24);
    // Into the still header it comes down to 1/8 first.
    ptv::DecodedArt art;
    ASSERT_EQ(ptv::decode_art(jpeg({.width = 4096, .height = 2304}), ArtRole::still_header, &art,
                              &stats),
              FetchClass::ok);
    EXPECT_EQ(stats.row_bytes, 512u * 3u);
    EXPECT_EQ(art.pixels.width, 480);
    EXPECT_EQ(art.pixels.height, 270);
}

TEST(Decode, NeverUpscales)
{
    ptv::DecodedArt art;
    ptv::DecodeStats stats;
    ASSERT_EQ(ptv::decode_art(jpeg({.width = 100, .height = 150}), ArtRole::poster, &art, &stats),
              FetchClass::ok);
    EXPECT_EQ(stats.eighths, 8);
    EXPECT_EQ(art.pixels.width, 100);
    EXPECT_EQ(art.pixels.height, 150);
    EXPECT_TRUE(art.facts.low_res);
    ASSERT_EQ(ptv::decode_art(png_filled(20, 10, 9, 9, 9, 255), ArtRole::logo, &art),
              FetchClass::ok);
    EXPECT_EQ(art.pixels.width, 20);
    EXPECT_EQ(art.pixels.height, 10);
    const auto small = ptv::box_downscale(art.pixels, 40, 40);
    EXPECT_EQ(small.width, 20);
    EXPECT_EQ(small.height, 10);
    // Under 180 wide a poster is low resolution; under 240 a still.
    ASSERT_EQ(ptv::decode_art(jpeg({.width = 180, .height = 270}), ArtRole::poster, &art),
              FetchClass::ok);
    EXPECT_FALSE(art.facts.low_res);
    ASSERT_EQ(ptv::decode_art(jpeg({.width = 239, .height = 134}), ArtRole::still, &art),
              FetchClass::ok);
    EXPECT_TRUE(art.facts.low_res);
    ASSERT_EQ(ptv::decode_art(jpeg({.width = 240, .height = 135}), ArtRole::still, &art),
              FetchClass::ok);
    EXPECT_FALSE(art.facts.low_res);
}

TEST(Decode, PngOver1024IsTooLarge)
{
    ptv::DecodedArt art;
    ptv::DecodeStats stats;
    EXPECT_EQ(ptv::decode_art(png_filled(1025, 8, 1, 2, 3, 255), ArtRole::logo, &art),
              FetchClass::too_large);
    EXPECT_EQ(ptv::decode_art(png_filled(8, 1025, 1, 2, 3, 255), ArtRole::logo, &art),
              FetchClass::too_large);
    ASSERT_EQ(ptv::decode_art(png_filled(1024, 1024, 1, 2, 3, 255), ArtRole::logo, &art, &stats),
              FetchClass::ok);
    EXPECT_EQ(art.pixels.width, 256);
    EXPECT_EQ(art.pixels.height, 256);
    EXPECT_EQ(art.pixels.rgba[0], 1);
    EXPECT_EQ(art.pixels.rgba[2], 3);
    EXPECT_EQ(stats.decoded_width, 1024);
}

TEST(Decode, PlateIsLightForDarkInkAndOpaqueForFullCover)
{
    // Ink on a transparent ground: a quarter of the picture.
    const auto inked = [](std::uint8_t ink)
    {
        std::vector<std::uint8_t> rgba(64u * 64u * 4u, 0);
        for (int y = 0; y < 32; ++y)
            for (int x = 0; x < 32; ++x)
            {
                auto *p = &rgba[(std::size_t(y) * 64 + x) * 4];
                p[0] = p[1] = p[2] = ink;
                p[3] = 255;
            }
        return png(64, 64, rgba);
    };
    ptv::DecodedArt art;
    ASSERT_EQ(ptv::decode_art(inked(10), ArtRole::logo, &art), FetchClass::ok);
    EXPECT_EQ(art.facts.plate, ptv::ArtPlate::light);
    EXPECT_NEAR(art.facts.cover, 0.25f, 0.01f);
    EXPECT_LT(art.facts.ink_luminance, 0.1f);
    ASSERT_EQ(ptv::decode_art(inked(240), ArtRole::logo, &art), FetchClass::ok);
    EXPECT_EQ(art.facts.plate, ptv::ArtPlate::dark);
    EXPECT_GT(art.facts.ink_luminance, 0.9f);
    ASSERT_EQ(ptv::decode_art(jpeg({.width = 200, .height = 100}), ArtRole::logo, &art),
              FetchClass::ok);
    EXPECT_EQ(art.facts.plate, ptv::ArtPlate::opaque);
    EXPECT_FLOAT_EQ(art.facts.cover, 1.0f);
    // A poster's dark tone is its most common dark colour.
    std::vector<std::uint8_t> rgba(30u * 45u * 4u);
    for (std::size_t i = 0; i < rgba.size(); i += 4)
    {
        const bool dark = i < rgba.size() * 2 / 3;
        rgba[i] = dark ? 80 : 250;
        rgba[i + 1] = dark ? 10 : 250;
        rgba[i + 2] = dark ? 20 : 250;
        rgba[i + 3] = 255;
    }
    ASSERT_EQ(ptv::decode_art(png(30, 45, rgba), ArtRole::poster, &art), FetchClass::ok);
    EXPECT_EQ(art.facts.dark_tone, 0x500a14u);
}

TEST(Decode, FillOnlyForOddRatios)
{
    ptv::DecodedArt art;
    ASSERT_EQ(ptv::decode_art(jpeg({.width = 600, .height = 900}), ArtRole::poster, &art),
              FetchClass::ok);
    EXPECT_TRUE(art.fill.rgba.empty());
    // A poster always carries its backdrop.
    EXPECT_EQ(art.backdrop.width, 96);
    EXPECT_EQ(art.backdrop.height, 144);
    // 4.6% off the box: drawn as cover, so no fill.
    ASSERT_EQ(ptv::decode_art(jpeg({.width = 600, .height = 860}), ArtRole::poster, &art),
              FetchClass::ok);
    EXPECT_TRUE(art.fill.rgba.empty());
    // 9% off, and a 16:9 picture as a poster: contained over the fill.
    ASSERT_EQ(ptv::decode_art(jpeg({.width = 600, .height = 825}), ArtRole::poster, &art),
              FetchClass::ok);
    EXPECT_EQ(art.fill.width, 96);
    ASSERT_EQ(ptv::decode_art(jpeg({.width = 1280, .height = 720}), ArtRole::poster, &art),
              FetchClass::ok);
    EXPECT_EQ(art.pixels.width, 300);
    EXPECT_EQ(art.fill.width, 96);
    EXPECT_EQ(art.fill.height, 53);
    // A still that is a still needs none; a still that is a poster does. Logos never.
    ASSERT_EQ(ptv::decode_art(jpeg({.width = 1280, .height = 720}), ArtRole::still, &art),
              FetchClass::ok);
    EXPECT_TRUE(art.fill.rgba.empty());
    EXPECT_TRUE(art.backdrop.rgba.empty());
    ASSERT_EQ(ptv::decode_art(jpeg({.width = 400, .height = 600}), ArtRole::still, &art),
              FetchClass::ok);
    EXPECT_EQ(art.fill.height, 144);
    ASSERT_EQ(ptv::decode_art(jpeg({.width = 400, .height = 100}), ArtRole::logo, &art),
              FetchClass::ok);
    EXPECT_TRUE(art.fill.rgba.empty());
    // The backdrop role is the small picture itself.
    ASSERT_EQ(ptv::decode_art(jpeg({.width = 780, .height = 439}), ArtRole::backdrop, &art),
              FetchClass::ok);
    EXPECT_EQ(art.pixels.width, 96);
    EXPECT_EQ(art.pixels.height, 54);
}

TEST(Decode, PremultipliedEdgesStayClean)
{
    // Opaque red beside fully transparent green: the green never bleeds in.
    std::vector<std::uint8_t> rgba(64u * 64u * 4u);
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x)
        {
            auto *p = &rgba[(std::size_t(y) * 64 + x) * 4];
            const bool red = (x + y) % 2 == 0;
            p[0] = red ? 255 : 0;
            p[1] = red ? 0 : 255;
            p[2] = 0;
            p[3] = red ? 255 : 0;
        }
    ptv::ImagePixels pixels;
    ASSERT_EQ(ptv::decode_to_box(png(64, 64, rgba), {16, 16}, &pixels), FetchClass::ok);
    ASSERT_EQ(pixels.width, 16);
    for (std::size_t i = 0; i < pixels.rgba.size(); i += 4)
    {
        EXPECT_EQ(pixels.rgba[i], 255) << i;
        EXPECT_EQ(pixels.rgba[i + 1], 0) << i;
        EXPECT_EQ(pixels.rgba[i + 3], 128) << i; // 127.5, rounded
    }
    // Fully transparent stays black and transparent, not undefined.
    const auto clear = ptv::box_downscale(
        {4, 4, std::vector<std::uint8_t>(64, 0)}, 2, 2);
    for (const auto value : clear.rgba)
        EXPECT_EQ(value, 0);
}

namespace
{
// `bytes` with a chunk added after IHDR.
Bytes with_chunk(Bytes bytes, const char *type, const Bytes &data)
{
    Bytes chunk;
    const auto put32 = [&](std::uint32_t value)
    {
        for (int shift = 24; shift >= 0; shift -= 8)
            chunk.push_back(std::uint8_t(value >> shift));
    };
    put32(std::uint32_t(data.size()));
    chunk.insert(chunk.end(), type, type + 4);
    chunk.insert(chunk.end(), data.begin(), data.end());
    put32(std::uint32_t(crc32(0, chunk.data() + 4, uInt(data.size() + 4))));
    bytes.insert(bytes.begin() + 33, chunk.begin(), chunk.end());
    return bytes;
}
// An Adam7 PNG: the simplified writer cannot make one.
Bytes interlaced_png(int width, int height)
{
    Bytes bytes;
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    png_infop info = png_create_info_struct(png);
    png_set_write_fn(
        png, &bytes,
        [](png_structp writer, png_bytep data, png_size_t size)
        {
            auto *out = static_cast<Bytes *>(png_get_io_ptr(writer));
            out->insert(out->end(), data, data + size);
        },
        nullptr);
    png_set_IHDR(png, info, png_uint_32(width), png_uint_32(height), 8, PNG_COLOR_TYPE_RGB,
                 PNG_INTERLACE_ADAM7, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    std::vector<std::uint8_t> pixels(std::size_t(width) * height * 3);
    for (std::size_t i = 0; i < pixels.size(); i += 3)
    {
        pixels[i] = 10;
        pixels[i + 1] = 200;
        pixels[i + 2] = 30;
    }
    std::vector<png_bytep> rows(static_cast<std::size_t>(height));
    for (int y = 0; y < height; ++y)
        rows[std::size_t(y)] = pixels.data() + std::size_t(y) * width * 3;
    png_write_info(png, info);
    png_write_image(png, rows.data());
    png_write_end(png, nullptr);
    png_destroy_write_struct(&png, &info);
    return bytes;
}
} // namespace

TEST(Decode, PngChunksThatInflateAreRefused)
{
    const auto plain = png_filled(1, 1, 1, 2, 3, 255);
    ptv::ImagePixels pixels;
    const auto box = ptv::art_box(ArtRole::logo);
    // zTXt: 8 KB that inflates to 8 MB, 70 times.
    Bytes text{'k', 0, 0};
    const Bytes zeros(8000000, 0);
    Bytes packed(compressBound(uLong(zeros.size())));
    uLongf size = uLongf(packed.size());
    ASSERT_EQ(compress2(packed.data(), &size, zeros.data(), uLong(zeros.size()), 9), Z_OK);
    text.insert(text.end(), packed.begin(), packed.begin() + long(size));
    auto bomb = plain;
    for (int i = 0; i < 70; ++i)
        bomb = with_chunk(bomb, "zTXt", text);
    const auto start = std::chrono::steady_clock::now();
    EXPECT_EQ(ptv::decode_to_box(bomb, box, &pixels), FetchClass::decode_failed);
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(200));
    // Compressed text is held to 4 KiB in all; uncompressed text (an XMP packet) only counts
    // as a chunk; a large profile is refused.
    // About `size` bytes of valid zlib: random bytes, stored.
    const auto compressed = [](std::size_t size, bool itxt)
    {
        Bytes raw(size), packed(compressBound(uLong(size)));
        std::uint32_t seed = 3;
        for (auto &byte : raw)
            byte = std::uint8_t((seed = seed * 1664525u + 1013904223u) >> 24);
        uLongf length = uLongf(packed.size());
        EXPECT_EQ(compress2(packed.data(), &length, raw.data(), uLong(raw.size()), 0), Z_OK);
        packed.resize(length);
        Bytes chunk = itxt ? Bytes{'k', 0, 1, 0, 0, 0} : Bytes{'k', 0, 0};
        chunk.insert(chunk.end(), packed.begin(), packed.end());
        return chunk;
    };
    EXPECT_EQ(ptv::decode_to_box(with_chunk(plain, "zTXt", compressed(1000, false)), box, &pixels),
              FetchClass::ok);
    EXPECT_EQ(ptv::decode_to_box(with_chunk(plain, "iTXt", compressed(5000, true)), box, &pixels),
              FetchClass::decode_failed);
    EXPECT_EQ(ptv::decode_to_box(with_chunk(with_chunk(plain, "zTXt", compressed(2500, false)),
                                            "iTXt", compressed(2500, true)),
                                 box, &pixels),
              FetchClass::decode_failed);
    Bytes xmp{'X', 'M', 'L', ':', 'c', 'o', 'm', '.', 'a', 'd', 'o', 'b', 'e', '.',
              'x', 'm', 'p', 0,   0,   0,   0,   0};
    const std::string packet = "<x:xmpmeta>" + std::string(70000, ' ') + "</x:xmpmeta>";
    xmp.insert(xmp.end(), packet.begin(), packet.end());
    EXPECT_EQ(ptv::decode_to_box(with_chunk(plain, "iTXt", xmp), box, &pixels), FetchClass::ok);
    // No keyword's end: taken as compressed.
    EXPECT_EQ(ptv::decode_to_box(with_chunk(plain, "iTXt", Bytes(5000, 'a')), box, &pixels),
              FetchClass::decode_failed);
    EXPECT_EQ(ptv::decode_to_box(with_chunk(plain, "iCCP", Bytes(64 * 1024 + 1, 'a')), box,
                                 &pixels),
              FetchClass::decode_failed);
    auto many = plain;
    for (int i = 0; i < 60; ++i)
        many = with_chunk(many, "tEXt", {'k', 0, 'v'});
    EXPECT_EQ(ptv::decode_to_box(many, box, &pixels), FetchClass::ok);
    for (int i = 0; i < 5; ++i)
        many = with_chunk(many, "tEXt", {'k', 0, 'v'});
    EXPECT_EQ(ptv::decode_to_box(many, box, &pixels), FetchClass::decode_failed);
}

TEST(Decode, InterlacedPngDecodes)
{
    ptv::DecodedArt art;
    ASSERT_EQ(ptv::decode_art(interlaced_png(513, 301), ArtRole::logo, &art), FetchClass::ok);
    EXPECT_EQ(art.pixels.width, 256);
    EXPECT_EQ(art.pixels.height, 150);
    EXPECT_EQ(art.pixels.rgba[0], 10);
    EXPECT_EQ(art.pixels.rgba[1], 200);
    EXPECT_EQ(art.pixels.rgba[3], 255);
}

TEST(Decode, FineStripesAtAnOddRatioDoNotAlias)
{
    // One-pixel stripes, 375 -> 300: each output pixel covers 1.25 columns, so it always
    // holds some of both. Whole-pixel spans would show pure black and white bands.
    std::vector<std::uint8_t> rgba(375u * 7u * 4u);
    for (int y = 0; y < 7; ++y)
        for (int x = 0; x < 375; ++x)
        {
            auto *p = &rgba[(std::size_t(y) * 375 + x) * 4];
            p[0] = p[1] = p[2] = x % 2 ? 255 : 0;
            p[3] = 255;
        }
    const auto scaled = ptv::box_downscale({375, 7, rgba}, 300, 5);
    ASSERT_EQ(scaled.width, 300);
    ASSERT_EQ(scaled.height, 5);
    double sum = 0;
    for (std::size_t i = 0; i < scaled.rgba.size(); i += 4)
    {
        EXPECT_GE(scaled.rgba[i], 50) << i / 4;
        EXPECT_LE(scaled.rgba[i], 205) << i / 4;
        EXPECT_EQ(scaled.rgba[i + 3], 255);
        sum += scaled.rgba[i];
    }
    EXPECT_NEAR(sum / (300 * 5), 127.5, 1.0);
    // Odd sizes keep a flat colour exactly, and round halves up.
    ptv::DecodedArt art;
    ASSERT_EQ(ptv::decode_art(png_filled(375, 561, 200, 7, 99, 255), ArtRole::poster, &art),
              FetchClass::ok);
    EXPECT_EQ(art.pixels.width, 300);
    EXPECT_EQ(art.pixels.height, 448);
    for (std::size_t i = 0; i < art.pixels.rgba.size(); i += 4)
        ASSERT_TRUE(art.pixels.rgba[i] == 200 && art.pixels.rgba[i + 1] == 7 &&
                    art.pixels.rgba[i + 2] == 99 && art.pixels.rgba[i + 3] == 255)
            << i / 4;
    const auto half = ptv::box_downscale({2, 1, {0, 0, 0, 255, 255, 255, 255, 255}}, 1, 1);
    EXPECT_EQ(half.rgba[0], 128);
    // Over the side cap, nothing.
    EXPECT_TRUE(ptv::box_downscale({4097, 1, std::vector<std::uint8_t>(4097 * 4)}, 1, 1)
                    .rgba.empty());
}
