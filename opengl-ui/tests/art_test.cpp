// ProsperoTV - Artwork addresses by role, download classes, and the failure cache.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/art_fetch.hpp"
#include "tv/art_url.hpp"
#include "tv/art_service.hpp"
#include "host_platform.hpp"

#include <gtest/gtest.h>
#include <jpeglib.h>
#include <png.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace
{
using ptv::ArtRole;
using ptv::FetchClass;

constexpr char kTmdb[] = "https://image.tmdb.org/t/p/";
constexpr char kArt[] = "https://art.example.test";

std::string tmdb(const std::string &size, const std::string &file = "abc.jpg")
{
    return kTmdb + size + "/" + file;
}

std::vector<std::uint8_t> bytes_of(const std::string &text)
{
    return {text.begin(), text.end()};
}
std::vector<std::uint8_t> jpeg_like(std::size_t size)
{
    std::vector<std::uint8_t> bytes(size, 0x11);
    bytes[0] = 0xff;
    bytes[1] = 0xd8;
    bytes[2] = 0xff;
    return bytes;
}
std::vector<std::uint8_t> png_like(std::size_t size)
{
    auto bytes = bytes_of("\x89PNG\r\n\x1a\n");
    bytes.resize(size, 0x22);
    return bytes;
}
std::vector<std::uint8_t> png_picture(unsigned width, unsigned height)
{
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4, 200);
    png_image png{};
    png.version = PNG_IMAGE_VERSION;
    png.width = width;
    png.height = height;
    png.format = PNG_FORMAT_RGBA;
    png_alloc_size_t size = 0;
    EXPECT_NE(png_image_write_to_memory(&png, nullptr, &size, 0, pixels.data(), 0, nullptr), 0);
    std::vector<std::uint8_t> bytes(size);
    EXPECT_NE(png_image_write_to_memory(&png, bytes.data(), &size, 0, pixels.data(), 0, nullptr),
              0);
    bytes.resize(size);
    png_image_free(&png);
    return bytes;
}

// Noise at quality 95: about 0.75 bytes a pixel, like a photograph.
std::vector<std::uint8_t> noisy_jpeg(unsigned width, unsigned height, bool progressive = false)
{
    jpeg_compress_struct encoder{};
    jpeg_error_mgr error{};
    encoder.err = jpeg_std_error(&error);
    jpeg_create_compress(&encoder);
    unsigned char *memory = nullptr;
    unsigned long size = 0;
    jpeg_mem_dest(&encoder, &memory, &size);
    encoder.image_width = width;
    encoder.image_height = height;
    encoder.input_components = 3;
    encoder.in_color_space = JCS_RGB;
    jpeg_set_defaults(&encoder);
    jpeg_set_quality(&encoder, 95, TRUE);
    if (progressive)
        jpeg_simple_progression(&encoder);
    jpeg_start_compress(&encoder, TRUE);
    std::vector<unsigned char> row(std::size_t(width) * 3);
    std::uint32_t seed = 1;
    while (encoder.next_scanline < encoder.image_height)
    {
        for (std::size_t x = 0; x < row.size(); ++x)
        {
            seed = seed * 1664525u + 1013904223u;
            row[x] = static_cast<unsigned char>(96 + ((seed >> 24) & 63) + x % 64);
        }
        JSAMPROW rows[] = {row.data()};
        jpeg_write_scanlines(&encoder, rows, 1);
    }
    jpeg_finish_compress(&encoder);
    std::vector<std::uint8_t> bytes(memory, memory + size);
    std::free(memory);
    jpeg_destroy_compress(&encoder);
    return bytes;
}

// The stand-in network, answering each URL with a file of its own.
class ArtFetch : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        host::reset();
        char pattern[] = "/tmp/prosperotv-art-XXXXXX";
        dir_ = mkdtemp(pattern);
        host::set_network(true, "", 0);
        host::set_unix_time(1000);
    }
    void TearDown() override
    {
        host::reset();
        std::filesystem::remove_all(dir_);
    }
    void serve(const std::string &url, const std::vector<std::uint8_t> &bytes)
    {
        const auto file = dir_ + "/" + std::to_string(++files_);
        std::ofstream(file, std::ios::binary)
            .write(reinterpret_cast<const char *>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
        host::set_network_response(url, file);
    }
    ptv::ImageFetch fetch(const std::string &url, std::size_t max = ptv::kArtJpegCap)
    {
        return ptv::fetch_image(fetcher_, url.c_str(), &bytes_, max);
    }
    FetchClass serving(const std::vector<std::uint8_t> &bytes)
    {
        const auto url = std::string(kArt) + "/" + std::to_string(++files_) + ".img";
        serve(url, bytes);
        return fetch(url).cls;
    }
    std::string dir_;
    unsigned files_ = 0;
    ptv::ArtFetcher fetcher_;
    std::vector<std::uint8_t> bytes_;
};

} // namespace

TEST(ArtUrl, RewritesOnlyRealTmdb)
{
    EXPECT_EQ(ptv::art_fetch_url(tmdb("original"), ArtRole::poster), tmdb("w342"));
    EXPECT_EQ(ptv::art_fetch_url("http://image.tmdb.org/t/p/original/abc.jpg", ArtRole::poster),
              "http://image.tmdb.org/t/p/w342/abc.jpg");
    EXPECT_EQ(ptv::art_fetch_url("HTTPS://Image.TMDB.org/t/p/w500/abc.jpg", ArtRole::poster),
              "HTTPS://Image.TMDB.org/t/p/w342/abc.jpg");
    EXPECT_EQ(ptv::art_fetch_url(tmdb("w600_and_h900_bestv2"), ArtRole::poster), tmdb("w342"));
    EXPECT_EQ(ptv::art_fetch_url(tmdb("original", "abc.jpg?v=2#top"), ArtRole::poster),
              tmdb("w342", "abc.jpg?v=2#top"));
    for (const std::string url : {
             "https://image.tmdb.org.evil.example/t/p/original/abc.jpg",
             "https://cdn.example/t/p/original/abc.jpg",
             "https://evil.example/image.tmdb.org/t/p/original/abc.jpg",
             "https://user@image.tmdb.org/t/p/original/abc.jpg",
             "https://image.tmdb.org:8443/t/p/original/abc.jpg",
             "https://image.tmdb.org/t/p/original/dir/abc.jpg",
             "https://image.tmdb.org/t/p/original/",
             "https://image.tmdb.org/t/p//abc.jpg",
             "https://image.tmdb.org/t/p/ORIGINAL/abc.jpg",
             "https://image.tmdb.org/t/x/original/abc.jpg",
             "https://image.tmdb.org/T/p/original/abc.jpg",
             "https://image.tmdb.org",
             "ftp://image.tmdb.org/t/p/original/abc.jpg",
             "image.tmdb.org/t/p/original/abc.jpg",
             "https://art.example.test/?u=https://image.tmdb.org/t/p/original/abc.jpg",
             "",
         })
    {
        EXPECT_EQ(ptv::art_fetch_url(url, ArtRole::poster), url) << url;
        EXPECT_EQ(ptv::art_smaller_url(url, ArtRole::still_header), "") << url;
    }
}

TEST(ArtUrl, EverySizeMapsByRole)
{
    const std::pair<ArtRole, const char *> roles[] = {
        {ArtRole::poster, "w342"},
        {ArtRole::still, "w300"},
        {ArtRole::still_header, "original"},
        {ArtRole::backdrop, "w780"},
    };
    for (const char *from : {"original", "w1280", "w2000", "w600_and_h900_bestv2", "h632", "w"})
        for (const auto &[role, size] : roles)
        {
            EXPECT_EQ(ptv::art_fetch_url(tmdb(from), role), tmdb(size)) << from << " " << size;
            EXPECT_EQ(ptv::tmdb_size(role), size);
        }
    // A size already narrower than the role's is kept; a wider one comes down. The header
    // still's "original" has no width: it is asked for whatever the size.
    for (const char *from : {"w92", "w154", "w185"})
        for (const auto &[role, size] : roles)
            EXPECT_EQ(ptv::art_fetch_url(tmdb(from), role),
                      tmdb(role == ArtRole::still_header ? "original" : from))
                << from << " " << size;
    EXPECT_EQ(ptv::art_fetch_url(tmdb("w300"), ArtRole::poster), tmdb("w300"));
    EXPECT_EQ(ptv::art_fetch_url(tmdb("w342"), ArtRole::still), tmdb("w300"));
    EXPECT_EQ(ptv::art_fetch_url(tmdb("w500"), ArtRole::poster), tmdb("w342"));
    EXPECT_EQ(ptv::art_fetch_url(tmdb("w500"), ArtRole::backdrop), tmdb("w500"));
    EXPECT_EQ(ptv::art_fetch_url(tmdb("w1000000"), ArtRole::poster), tmdb("w342"));
    // Over the cap, the header still falls back to the row's size; nothing else has a fallback.
    EXPECT_EQ(ptv::art_smaller_url(tmdb("original"), ArtRole::still_header), tmdb("w300"));
    EXPECT_EQ(ptv::art_smaller_url(tmdb("w780"), ArtRole::still_header), tmdb("w300"));
    for (const auto role : {ArtRole::poster, ArtRole::still, ArtRole::backdrop, ArtRole::logo})
        EXPECT_EQ(ptv::art_smaller_url(tmdb("original"), role), "");
    EXPECT_EQ(ptv::art_fetch_url(std::string(kArt) + "/a.png", ArtRole::still),
              std::string(kArt) + "/a.png");
}

TEST(ArtUrl, LogosAreNeverRewritten)
{
    EXPECT_EQ(ptv::tmdb_size(ArtRole::logo), "");
    for (const char *from : {"original", "w92", "w500"})
        EXPECT_EQ(ptv::art_fetch_url(tmdb(from, "logo.png"), ArtRole::logo),
                  tmdb(from, "logo.png"));
}

TEST_F(ArtFetch, A404OnTheRewriteFallsBackOnceAndCachesUnderTheOriginal)
{
    const auto original = tmdb("original");
    const auto rewritten = tmdb("w342");
    serve(original, png_picture(40, 60)); // the rewrite is not served: a 404
    const auto attempts = ptv::fetch_art(fetcher_, original, rewritten, false, &bytes_);
    ASSERT_EQ(attempts.size(), 2u);
    EXPECT_EQ(attempts[0].url, rewritten);
    EXPECT_EQ(attempts[0].fetch.cls, FetchClass::not_found);
    EXPECT_EQ(attempts[0].fetch.http_status, 404);
    EXPECT_EQ(attempts[1].url, original);
    EXPECT_EQ(attempts[1].fetch.cls, FetchClass::ok);
    EXPECT_FALSE(bytes_.empty());

    // Missing everywhere: still only one fallback.
    const auto gone = ptv::fetch_art(fetcher_, tmdb("original", "gone.jpg"),
                                     tmdb("w342", "gone.jpg"), false, &bytes_);
    ASSERT_EQ(gone.size(), 2u);
    EXPECT_EQ(gone[1].fetch.cls, FetchClass::not_found);
    EXPECT_TRUE(bytes_.empty());

    // In the cache: the picture is kept under the original, and the rewrite's not_found sends
    // the next lookup straight to the original.
    unsigned uploads = 0;
    ptv::ArtService cache;
    cache.resume([&](const ptv::ImagePixels &) { return ++uploads; }, [](std::uint32_t) {});
    const auto shown = [&]
    {
        for (int wait = 0; wait < 500 && cache.find(original, ArtRole::poster).id == 0; ++wait)
        {
            cache.want_each({{original, ArtRole::poster}});
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return cache.find(original, ArtRole::poster).id != 0;
    };
    const auto before = host::art_connections().urls.size();
    ASSERT_TRUE(shown());
    auto urls = host::art_connections().urls;
    ASSERT_EQ(urls.size(), before + 2);
    EXPECT_EQ(urls[before], rewritten);
    EXPECT_EQ(urls[before + 1], original);
    EXPECT_EQ(cache.find(rewritten, ArtRole::poster).id, 0u);
    cache.clear();
    ASSERT_TRUE(shown());
    urls = host::art_connections().urls;
    ASSERT_EQ(urls.size(), before + 3);
    EXPECT_EQ(urls.back(), original);
    // A day later the rewrite is asked for again.
    cache.clear();
    host::set_unix_time(1000 + 24 * 3600);
    ASSERT_TRUE(shown());
    EXPECT_EQ(host::art_connections().urls.at(before + 3), rewritten);
}

TEST_F(ArtFetch, A403NeverFallsBack)
{
    const auto original = tmdb("original");
    serve(original, png_picture(4, 6));
    for (const int status : {400, 401, 403, 429, 500, 503})
    {
        host::set_host_status("https://image.tmdb.org", status);
        const auto attempts = ptv::fetch_art(fetcher_, original, tmdb("w342"), false, &bytes_);
        ASSERT_EQ(attempts.size(), 1u) << status;
        EXPECT_EQ(attempts[0].fetch.cls, status < 429 ? FetchClass::refused : FetchClass::transient)
            << status;
        EXPECT_EQ(attempts[0].fetch.http_status, status);
    }
    host::set_host_status("https://image.tmdb.org", 0);
    host::set_host_down("https://image.tmdb.org", true);
    EXPECT_EQ(ptv::fetch_art(fetcher_, original, tmdb("w342"), false, &bytes_).size(), 1u);
    host::set_host_down("https://image.tmdb.org", false);
    // The rewrite known missing: only the original.
    const auto direct = ptv::fetch_art(fetcher_, original, tmdb("w342"), true, &bytes_);
    ASSERT_EQ(direct.size(), 1u);
    EXPECT_EQ(direct[0].url, original);
    EXPECT_EQ(direct[0].fetch.cls, FetchClass::ok);
    // Not rewritten: one attempt whatever the answer.
    EXPECT_EQ(ptv::fetch_art(fetcher_, std::string(kArt) + "/x.jpg", std::string(kArt) + "/x.jpg",
                             false, &bytes_)
                  .size(),
              1u);
}

TEST_F(ArtFetch, StatusesAndTransportFailuresHaveTheirClass)
{
    const std::string url = std::string(kArt) + "/a.png";
    serve(url, png_like(100));
    EXPECT_EQ(fetch(url).cls, FetchClass::ok);
    EXPECT_EQ(fetch(url).http_status, 200);
    EXPECT_EQ(bytes_.size(), 100u);
    const std::pair<int, FetchClass> statuses[] = {
        {404, FetchClass::not_found}, {410, FetchClass::not_found}, {400, FetchClass::refused},
        {401, FetchClass::refused},   {403, FetchClass::refused},   {418, FetchClass::refused},
        {429, FetchClass::transient}, {500, FetchClass::transient}, {502, FetchClass::transient},
        {503, FetchClass::transient}, {204, FetchClass::transient}, {302, FetchClass::transient},
    };
    for (const auto &[status, cls] : statuses)
    {
        host::set_host_status(kArt, status);
        EXPECT_EQ(fetch(url).cls, cls) << status;
        EXPECT_TRUE(bytes_.empty()) << status;
    }
    // Only a 200 is a picture, whatever the body.
    host::set_host_status(kArt, 206);
    EXPECT_EQ(fetch(url).cls, FetchClass::transient);
    EXPECT_TRUE(bytes_.empty());
    host::set_host_status(kArt, 0);
    EXPECT_EQ(fetch(std::string(kArt) + "/unknown.png").cls, FetchClass::not_found);
    for (const int native : {-10006, -10007, -10028, -1})
    {
        host::set_host_down(kArt, true, native);
        EXPECT_EQ(fetch(url).cls, FetchClass::transient) << native;
    }
    host::set_host_down(kArt, false);
    host::set_network(false, "", 0);
    EXPECT_EQ(fetch(url).cls, FetchClass::transient);
    host::set_network(true, "", 0);
    EXPECT_EQ(fetch("file:///etc/passwd").cls, FetchClass::refused);
    // Let go: cancelled, never a failure to remember.
    host::set_network(true, "", 200);
    const iptv::http::RequestControl control{[](void *) { return true; }, nullptr, nullptr};
    EXPECT_EQ(ptv::fetch_image(fetcher_, url.c_str(), &bytes_, ptv::kArtJpegCap, &control).cls,
              FetchClass::cancelled);
    // Let go just as the answer came: still cancelled, even for a 404.
    host::set_network(true, "", 0);
    for (const int status : {0, 404})
    {
        host::set_host_status(kArt, status);
        int asked = 0;
        const iptv::http::RequestControl late{
            [](void *count) { return ++*static_cast<int *>(count) > 1; }, &asked, nullptr};
        EXPECT_EQ(ptv::fetch_image(fetcher_, url.c_str(), &bytes_, ptv::kArtJpegCap, &late).cls,
                  FetchClass::cancelled)
            << status;
        EXPECT_TRUE(bytes_.empty());
    }
    host::set_host_status(kArt, 0);
}

TEST_F(ArtFetch, HtmlWithA200IsTransient)
{
    EXPECT_EQ(serving(bytes_of("<!DOCTYPE html><html><body>Not here</body></html>")),
              FetchClass::transient);
    EXPECT_EQ(serving(bytes_of("\xef\xbb\xbf\r\n  <html><head></head></html>")),
              FetchClass::transient);
    EXPECT_EQ(serving(bytes_of("{\"error\":\"no such picture\"}")), FetchClass::transient);
    EXPECT_EQ(serving(bytes_of("<?xml version=\"1.0\"?><error>gone</error>")),
              FetchClass::transient);
    EXPECT_EQ(serving({}), FetchClass::transient);
    // Unknown binary may be an error page too: not remembered for a day.
    EXPECT_EQ(serving({0x00, 0x01, 0x02, 0x03, 0x04, 0x05}), FetchClass::transient);
    EXPECT_EQ(serving(bytes_of(std::string("RIFF\x10\x00\x00\x00"
                                           "AVI LIST",
                                           16))),
              FetchClass::transient);
    EXPECT_EQ(ptv::sniff_art(bytes_of("<html>")), ptv::ArtFormat::text);
    EXPECT_EQ(ptv::sniff_art(std::vector<std::uint8_t>{0x00, 0x10}), ptv::ArtFormat::unknown);
    EXPECT_EQ(ptv::sniff_art(jpeg_like(3)), ptv::ArtFormat::jpeg);
    EXPECT_EQ(ptv::sniff_art(png_like(8)), ptv::ArtFormat::png);
    EXPECT_EQ(ptv::sniff_art(bytes_of("\x89PNG\r\n\x1a")), ptv::ArtFormat::unknown);
    EXPECT_NE(ptv::sniff_art(std::vector<std::uint8_t>{0xff, 0xd8}), ptv::ArtFormat::jpeg);
}

TEST_F(ArtFetch, SvgGifWebpSignaturesAreUnsupported)
{
    for (const auto &text : {
             std::string("GIF89a\x01\x00\x01\x00"),
             std::string("GIF87a"),
             std::string("RIFF\x24\x00\x00\x00WEBPVP8 ", 16),
             std::string("<svg xmlns=\"http://www.w3.org/2000/svg\"></svg>"),
             std::string("  \n<SVG></SVG>"),
             std::string("\xef\xbb\xbf<?xml version=\"1.0\"?>\n<!DOCTYPE svg>\n<svg></svg>"),
         })
    {
        EXPECT_EQ(ptv::sniff_art(bytes_of(text)), ptv::ArtFormat::unsupported) << text;
        EXPECT_EQ(serving(bytes_of(text)), FetchClass::unsupported) << text;
    }
    // An <svg> past the first KiB of an XML document is not looked for.
    EXPECT_EQ(ptv::sniff_art(bytes_of("<?xml?>" + std::string(1100, ' ') + "<svg/>")),
              ptv::ArtFormat::text);
}

TEST_F(ArtFetch, JpegMayBeFourMibPngTwo)
{
    constexpr std::size_t mib = 1024u * 1024u;
    EXPECT_EQ(serving(jpeg_like(4 * mib)), FetchClass::ok);
    EXPECT_EQ(bytes_.size(), 4 * mib);
    EXPECT_EQ(serving(jpeg_like(4 * mib + 1)), FetchClass::too_large);
    EXPECT_TRUE(bytes_.empty());
    EXPECT_EQ(serving(png_like(2 * mib)), FetchClass::ok);
    EXPECT_EQ(serving(png_like(2 * mib + 1)), FetchClass::too_large);
    auto html = bytes_of("<html>");
    html.resize(2 * mib + 1, ' ');
    EXPECT_EQ(serving(html), FetchClass::too_large);
    // A lower cap given by the caller holds for both.
    const std::string jpeg = std::string(kArt) + "/big.jpg";
    serve(jpeg, jpeg_like(mib + 1));
    EXPECT_EQ(fetch(jpeg, mib).cls, FetchClass::too_large);
    EXPECT_EQ(fetch(jpeg, mib + 1).cls, FetchClass::ok);
}

TEST_F(ArtFetch, HandlesAreReusedForKeepAlive)
{
    const std::string url = std::string(kArt) + "/a.png";
    serve(url, png_like(64));
    for (int i = 0; i < 5; ++i)
        EXPECT_EQ(fetch(url).cls, FetchClass::ok);
    auto connections = host::art_connections();
    EXPECT_EQ(connections.opened, 1u);
    EXPECT_EQ(connections.closed, 0u);
    ASSERT_EQ(connections.transfers.size(), 1u);
    EXPECT_EQ(connections.transfers[0], 5u);

    // Four at once: a fourth connection, closed once given back, and three kept.
    host::set_network(true, "", 100);
    {
        std::vector<std::thread> threads;
        for (int i = 0; i < 4; ++i)
            threads.emplace_back(
                [&]
                {
                    std::vector<std::uint8_t> bytes;
                    EXPECT_EQ(ptv::fetch_image(fetcher_, url.c_str(), &bytes).cls, FetchClass::ok);
                });
        for (auto &thread : threads)
            thread.join();
    }
    connections = host::art_connections();
    EXPECT_EQ(connections.opened, 4u);
    EXPECT_EQ(connections.closed, 1u);
    fetcher_.close_idle();
    EXPECT_EQ(host::art_connections().closed, 4u);
    host::set_network(true, "", 0);
    EXPECT_EQ(fetch(url).cls, FetchClass::ok);
    EXPECT_EQ(host::art_connections().opened, 5u);
}

TEST_F(ArtFetch, ConnectTimeoutIsFourSeconds)
{
    const std::string url = std::string(kArt) + "/a.png";
    serve(url, png_like(64));
    EXPECT_EQ(fetch(url).cls, FetchClass::ok);
    EXPECT_EQ(host::art_connections().connect_timeout_ms, 4000u);
    EXPECT_EQ(ptv::kArtConnectTimeoutMs, 4000u);
}

TEST(NegativeCache, TransientIsClearedWhenTheNetworkReturns)
{
    ptv::NegativeCache cache;
    cache.record("t", FetchClass::transient, 100);
    cache.record("r", FetchClass::refused, 100);
    cache.record("n", FetchClass::not_found, 100);
    cache.record("d", FetchClass::decode_failed, 100);
    EXPECT_EQ(cache.blocked("t", 101), FetchClass::transient);
    cache.network_returned();
    EXPECT_EQ(cache.blocked("t", 101), std::nullopt);
    EXPECT_EQ(cache.find("t"), nullptr);
    EXPECT_EQ(cache.blocked("r", 101), FetchClass::refused);
    EXPECT_EQ(cache.blocked("n", 101), FetchClass::not_found);
    EXPECT_EQ(cache.blocked("d", 101), FetchClass::decode_failed);
    EXPECT_EQ(cache.size(), 3u);
}

TEST(NegativeCache, OnlyNotFoundUnsupportedTooLargeAndDecodeFailedPersist)
{
    const std::pair<FetchClass, bool> classes[] = {
        {FetchClass::ok, false},         {FetchClass::transient, false},
        {FetchClass::refused, false},    {FetchClass::not_found, true},
        {FetchClass::unsupported, true}, {FetchClass::too_large, true},
        {FetchClass::cancelled, false},  {FetchClass::decode_failed, true},
    };
    for (const auto &[cls, persists] : classes)
        EXPECT_EQ(ptv::NegativeCache::persists(cls), persists) << int(cls);
    // Neither success nor a let-go download is a failure.
    ptv::NegativeCache cache;
    cache.record("a", FetchClass::ok, 100);
    cache.record("b", FetchClass::cancelled, 100);
    EXPECT_EQ(cache.size(), 0u);
}

TEST(NegativeCache, ExpiresAndIsClearedOnRefresh)
{
    constexpr std::uint64_t now = 1000, minute = 60, hour = 3600, day = 24 * hour;
    ptv::NegativeCache cache;
    const auto waits = [&](const char *url, FetchClass cls, std::uint64_t at, std::uint64_t wait)
    {
        cache.record(url, cls, at);
        EXPECT_EQ(cache.blocked(url, at + wait - 1), cls) << url << " " << wait;
        EXPECT_EQ(cache.blocked(url, at + wait), std::nullopt) << url << " " << wait;
    };
    waits("transient", FetchClass::transient, now, minute);
    waits("transient", FetchClass::transient, now + minute, 10 * minute);
    waits("transient", FetchClass::transient, now + 11 * minute, 10 * minute); // capped
    waits("refused", FetchClass::refused, now, 10 * minute);
    waits("refused", FetchClass::refused, now + 10 * minute, 10 * minute);
    waits("not_found", FetchClass::not_found, now, day);
    waits("unsupported", FetchClass::unsupported, now, day);
    waits("too_large", FetchClass::too_large, now, day);
    waits("decode_failed", FetchClass::decode_failed, now, hour);
    waits("decode_failed", FetchClass::decode_failed, now + hour, day);
    // Another class starts its own count.
    waits("transient", FetchClass::not_found, now, day);
    waits("transient", FetchClass::transient, now + day, minute);
    // A success forgets the count.
    cache.forget("decode_failed");
    waits("decode_failed", FetchClass::decode_failed, now + 2 * day, hour);

    // A source's refresh clears its own, and only its own.
    cache.record("mine", FetchClass::not_found, now, 7);
    cache.record("theirs", FetchClass::not_found, now, 8);
    cache.clear_source(7);
    EXPECT_EQ(cache.blocked("mine", now + 1), std::nullopt);
    EXPECT_EQ(cache.blocked("theirs", now + 1), FetchClass::not_found);
}

TEST(NegativeCache, HoldsAtMost4096LeastRecentlyUsedFirstOut)
{
    ptv::NegativeCache cache;
    for (std::size_t i = 0; i < ptv::NegativeCache::kCapacity; ++i)
        cache.record(std::to_string(i), FetchClass::not_found, 100);
    EXPECT_EQ(cache.blocked("0", 101), FetchClass::not_found); // used: now the newest
    cache.record("new", FetchClass::not_found, 100);
    EXPECT_EQ(cache.size(), ptv::NegativeCache::kCapacity);
    EXPECT_NE(cache.find("0"), nullptr);
    EXPECT_EQ(cache.find("1"), nullptr);
    EXPECT_NE(cache.find("2"), nullptr);
    EXPECT_NE(cache.find("new"), nullptr);
}

TEST_F(ArtFetch, TheCacheWaitsOutEachFailureAndShowsPostersAtTheirSize)
{
    const auto poster = tmdb("original", "p.png");
    serve(tmdb("w342", "p.png"), png_picture(34, 51));
    const std::string dead = std::string(kArt) + "/dead.png";
    const std::string logo = std::string(kArt) + "/logo.png";
    serve(logo, png_picture(16, 16));
    unsigned uploads = 0;
    ptv::ArtService cache;
    cache.resume([&](const ptv::ImagePixels &) { return ++uploads; }, [](std::uint32_t) {});
    const std::vector<ptv::ArtWant> wants{{poster, ArtRole::poster}, dead, logo};
    for (int wait = 0; wait < 1000 && (cache.find(poster, ArtRole::poster).id == 0 ||
                                       cache.find(logo, ArtRole::logo).id == 0);
         ++wait)
    {
        cache.want_each(wants);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_NE(cache.find(poster, ArtRole::poster).id, 0u);
    EXPECT_NE(cache.find(logo, ArtRole::logo).id, 0u);
    // The 404 is not asked for again within the day, however often the screen asks.
    for (int i = 0; i < 50; ++i)
    {
        cache.want_each(wants);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto urls = host::art_connections().urls;
    EXPECT_EQ(std::count(urls.begin(), urls.end(), dead), 1);
    EXPECT_EQ(std::count(urls.begin(), urls.end(), poster), 0);
    EXPECT_EQ(std::count(urls.begin(), urls.end(), tmdb("w342", "p.png")), 1);
}

// The scheduler's art fetch helpers for the ImageCache tests below.
namespace
{
using Uploads = unsigned;
void configure(ptv::ArtService &cache, Uploads &uploads, Uploads &released)
{
    cache.resume([&](const ptv::ImagePixels &) { return ++uploads; },
                 [&](std::uint32_t) { ++released; });
}
// Asks for `wants` each millisecond until `done` or a second has passed.
template <class Done>
void ask(ptv::ArtService &cache, const std::vector<ptv::ArtWant> &wants, Done done)
{
    for (int wait = 0; wait < 1000 && !done(); ++wait)
    {
        cache.want_each(wants);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
void ask_times(ptv::ArtService &cache, const std::vector<ptv::ArtWant> &wants, int times)
{
    int asked = 0;
    ask(cache, wants, [&] { return ++asked > times; });
}
long image_jobs()
{
    const auto passed = host::checkpoints_passed();
    return std::count_if(passed.begin(), passed.end(), [](const host::Pass &pass)
                         { return pass.job == "ptv-art" && pass.point == "start"; });
}
long smaller_passes()
{
    const auto passed = host::checkpoints_passed();
    return std::count_if(passed.begin(), passed.end(), [](const host::Pass &pass)
                         { return pass.job == "ptv-art" && pass.point == "network.smaller"; });
}
long requests_of(const std::string &url)
{
    const auto urls = host::art_connections().urls;
    return std::count(urls.begin(), urls.end(), url);
}
} // namespace

TEST_F(ArtFetch, TheCacheDownloadsNoMoreThanTheDecoderTakes)
{
    constexpr std::size_t mib = 1024u * 1024u;
    const std::string big = std::string(kArt) + "/big.jpg";
    const std::string broken = std::string(kArt) + "/broken.jpg";
    serve(big, jpeg_like(5 * mib));
    serve(broken, jpeg_like(3 * mib));
    Uploads uploads = 0, released = 0;
    ptv::ArtService cache;
    configure(cache, uploads, released);
    ask(cache, {big}, [&] { return cache.failures().find(big) != nullptr; });
    ASSERT_NE(cache.failures().find(big), nullptr);
    EXPECT_EQ(cache.failures().find(big)->cls, FetchClass::too_large);
    EXPECT_LE(host::art_connections().delivered, ptv::kArtJpegCap + 64 * 1024);
    // Bytes the decoder refuses are a decode failure, never too_large.
    ask(cache, {broken}, [&] { return cache.failures().find(broken) != nullptr; });
    ASSERT_NE(cache.failures().find(broken), nullptr);
    EXPECT_EQ(cache.failures().find(broken)->cls, FetchClass::decode_failed);
    ask_times(cache, {big, broken}, 30);
    EXPECT_EQ(requests_of(big), 1);
    EXPECT_EQ(requests_of(broken), 1);
    EXPECT_EQ(uploads, 0u);
}

TEST_F(ArtFetch, AnOutageNeverLengthensTheWait)
{
    const std::string url = std::string(kArt) + "/a.png";
    serve(url, png_like(64));
    host::set_network(false, "", 0);
    const auto offline = fetch(url);
    EXPECT_EQ(offline.cls, FetchClass::transient);
    EXPECT_FALSE(offline.answered);
    host::set_network(true, "", 0);
    for (const int native : {-10006, -10007, -10028, -1})
    {
        host::set_host_down(kArt, true, native);
        EXPECT_FALSE(fetch(url).answered) << native;
    }
    host::set_host_down(kArt, false);
    host::set_host_status(kArt, 503);
    const auto busy = fetch(url);
    EXPECT_EQ(busy.cls, FetchClass::transient);
    EXPECT_TRUE(busy.answered);
    host::set_host_status(kArt, 0);
    EXPECT_TRUE(serving(bytes_of("<html></html>")) == FetchClass::transient);

    ptv::NegativeCache cache;
    std::uint64_t now = 1000;
    for (int i = 0; i < 5; ++i, now += 60)
    {
        cache.record("down", offline, now);
        EXPECT_EQ(cache.blocked("down", now + 59), FetchClass::transient) << i;
        EXPECT_EQ(cache.blocked("down", now + 60), std::nullopt) << i;
    }
    cache.record("down", busy, now);
    cache.record("down", busy, now + 60);
    EXPECT_EQ(cache.blocked("down", now + 60 + 599), FetchClass::transient);
    // After answers that waited ten minutes, an outage is still a minute.
    now += 60 + 600;
    cache.record("down", offline, now);
    EXPECT_EQ(cache.blocked("down", now + 60), std::nullopt);
    cache.record("down", busy, now + 60);
    EXPECT_EQ(cache.blocked("down", now + 60 + 599), FetchClass::transient);
}

TEST_F(ArtFetch, ABlockedRewriteIsNotFetchedAndDoesNotFallBack)
{
    for (const int status : {403, 500})
    {
        host::reset();
        host::set_network(true, "", 0);
        host::set_unix_time(1000);
        const auto poster = tmdb("original", std::to_string(status) + ".png");
        const auto rewritten = tmdb("w342", std::to_string(status) + ".png");
        serve(poster, png_picture(20, 30));
        serve(rewritten, png_picture(20, 30));
        host::set_host_status("https://image.tmdb.org", status);
        Uploads uploads = 0, released = 0;
        ptv::ArtService cache;
        configure(cache, uploads, released);
        const std::vector<ptv::ArtWant> wants{{poster, ArtRole::poster}};
        ask(cache, wants, [&] { return cache.failures().find(rewritten) != nullptr; });
        ask_times(cache, wants, 50);
        EXPECT_EQ(requests_of(rewritten), 1) << status;
        EXPECT_EQ(requests_of(poster), 0) << status;
        // Once its wait is over, the rewrite is asked for again, and shows.
        host::set_host_status("https://image.tmdb.org", 0);
        host::set_unix_time(1000 + 600);
        ask(cache, wants, [&] { return cache.find(poster, ArtRole::poster).id != 0; });
        EXPECT_NE(cache.find(poster, ArtRole::poster).id, 0u) << status;
        EXPECT_EQ(requests_of(rewritten), 2) << status;
        EXPECT_EQ(requests_of(poster), 0) << status;
    }
}

TEST_F(ArtFetch, ATextureIsEvictedOnlyForAPictureThatArrived)
{
    Uploads uploads = 0, released = 0;
    // 64 logos of 8x8, and the pixels of the one in view.
    ptv::ArtService cache(65 * 8 * 8 * 4);
    configure(cache, uploads, released);
    const auto logo = std::string(kArt) + "/logo.png";
    serve(logo, png_picture(8, 8));
    std::vector<std::string> shown;
    for (int i = 0; i < 64; ++i)
    {
        const auto url = "https://more.example.test/logo.png?" + std::to_string(i);
        serve(url, png_picture(8, 8));
        ask(cache, {url}, [&] { return cache.find(url, ArtRole::logo).id != 0; });
        ASSERT_NE(cache.find(url, ArtRole::logo).id, 0u) << i;
        shown.push_back(url);
    }
    // A failed fetch makes no room.
    const auto dead = std::string(kArt) + "/dead.png";
    ask(cache, {dead}, [&] { return cache.failures().find(dead) != nullptr; });
    ask_times(cache, {dead}, 5);
    EXPECT_EQ(released, 0u);
    for (const auto &url : shown)
        EXPECT_NE(cache.find(url, ArtRole::logo).id, 0u) << url;
    // A picture that arrives takes the oldest one's place.
    ask(cache, {logo}, [&] { return cache.find(logo, ArtRole::logo).id != 0; });
    EXPECT_NE(cache.find(logo, ArtRole::logo).id, 0u);
    EXPECT_EQ(released, 1u);
    EXPECT_EQ(cache.find(shown.front(), ArtRole::logo).id, 0u);
    // With every picture in view, the one free place goes to one of two that arrive; the other
    // takes no place, and waits.
    shown.erase(shown.begin());
    const auto late = std::string(kArt) + "/late.png", later = std::string(kArt) + "/later.png";
    serve(late, png_picture(8, 8));
    serve(later, png_picture(8, 8));
    host::set_network(true, "", 50);
    std::vector<ptv::ArtWant> wants(shown.begin(), shown.end());
    wants.emplace_back(late);
    wants.emplace_back(later);
    cache.want_each(wants); // the logo is out of view, its pixels dropped: the fetches start
    wants.emplace_back(logo);
    ask_times(cache, wants, 200);
    EXPECT_EQ(requests_of(late), 1);
    EXPECT_EQ(requests_of(later), 1);
    EXPECT_EQ(
        (cache.find(late, ArtRole::logo).id != 0) + (cache.find(later, ArtRole::logo).id != 0), 1);
    EXPECT_EQ(released, 1u);
    EXPECT_NE(cache.find(logo, ArtRole::logo).id, 0u);
    for (const auto &url : shown)
        EXPECT_NE(cache.find(url, ArtRole::logo).id, 0u) << url;
}

TEST_F(ArtFetch, AnUnsizedBodyThatDoesNotDecodeIsTransientOnce)
{
    const auto url = std::string(kArt) + "/cut.jpg";
    const auto sized = std::string(kArt) + "/sized.jpg";
    serve(url, jpeg_like(100));
    serve(sized, jpeg_like(100));
    Uploads uploads = 0, released = 0;
    ptv::ArtService cache;
    configure(cache, uploads, released);
    ask(cache, {sized}, [&] { return cache.failures().find(sized) != nullptr; });
    ASSERT_NE(cache.failures().find(sized), nullptr);
    EXPECT_EQ(cache.failures().find(sized)->cls, FetchClass::decode_failed);
    host::serve_art_unsized(true);
    EXPECT_FALSE(fetch(url).sized);
    ask(cache, {url}, [&] { return cache.failures().find(url) != nullptr; });
    ASSERT_NE(cache.failures().find(url), nullptr);
    EXPECT_EQ(cache.failures().find(url)->cls, FetchClass::transient);
    host::set_unix_time(1000 + 60);
    ask(cache, {url}, [&] { return requests_of(url) == 3; }); // with fetch() above
    ask_times(cache, {url}, 5);
    EXPECT_EQ(cache.failures().find(url)->cls, FetchClass::decode_failed);
}

TEST_F(ArtFetch, AHeaderStillOfAboutOnePointFiveMbGetsAPicture)
{
    const auto asked = tmdb("w300", "still.jpg");
    const auto bytes = noisy_jpeg(1920, 1080);
    EXPECT_GT(bytes.size(), 1000u * 1000u);
    EXPECT_LT(bytes.size(), 2500u * 1000u);
    serve(tmdb("original", "still.jpg"), bytes);
    int width = 0, height = 0;
    ptv::ArtService cache;
    cache.resume(
        [&](const ptv::ImagePixels &pixels)
        {
            width = pixels.width;
            height = pixels.height;
            return 1u;
        },
        [](std::uint32_t) {});
    ask(cache, {{asked, ArtRole::still_header}},
        [&] { return cache.find(asked, ArtRole::still_header).id != 0; });
    EXPECT_NE(cache.find(asked, ArtRole::still_header).id, 0u);
    EXPECT_EQ(width, 480);
    EXPECT_EQ(height, 270);
    EXPECT_EQ(requests_of(tmdb("original", "still.jpg")), 1);
    EXPECT_EQ(requests_of(asked), 0);
}

TEST_F(ArtFetch, AHeaderStillTooLargeFallsBackToTheRowSizeOnce)
{
    constexpr std::size_t mib = 1024u * 1024u;
    // Over the byte cap, and over the progressive cap: each falls back to w300.
    const std::vector<std::pair<std::string, std::vector<std::uint8_t>>> originals{
        {"bytes.jpg", jpeg_like(5 * mib)},
        {"header.jpg", [] {
             // A progressive frame header claiming 3000 x 2000.
             auto bytes = noisy_jpeg(16, 16, true);
             const std::uint8_t marker[] = {0xff, 0xc2};
             const auto sof =
                 std::search(bytes.begin(), bytes.end(), std::begin(marker), std::end(marker));
             const std::uint8_t size[] = {0x07, 0xd0, 0x0b, 0xb8};
             std::copy(std::begin(size), std::end(size), sof + 5);
             return bytes;
         }()},
    };
    for (const auto &[file, original] : originals)
    {
        const auto asked = tmdb("w780", file);
        serve(tmdb("original", file), original);
        serve(tmdb("w300", file), png_picture(30, 17));
        Uploads uploads = 0, released = 0;
        ptv::ArtService cache;
        configure(cache, uploads, released);
        const std::vector<ptv::ArtWant> wants{{asked, ArtRole::still_header}};
        const auto jobs_before = image_jobs(), smaller_before = smaller_passes();
        ask(cache, wants, [&] { return cache.find(asked, ArtRole::still_header).id != 0; });
        EXPECT_NE(cache.find(asked, ArtRole::still_header).id, 0u) << file;
        EXPECT_EQ(image_jobs() - jobs_before, 1) << file; // the fallback is in the same job
        EXPECT_EQ(smaller_passes() - smaller_before, 1) << file; // after its own checkpoint
        ASSERT_NE(cache.failures().find(tmdb("original", file)), nullptr) << file;
        EXPECT_EQ(requests_of(tmdb("original", file)), 1) << file;
        EXPECT_EQ(requests_of(tmdb("w300", file)), 1) << file;
        // Asked again, it goes straight to w300.
        cache.clear();
        ask(cache, wants, [&] { return cache.find(asked, ArtRole::still_header).id != 0; });
        EXPECT_NE(cache.find(asked, ArtRole::still_header).id, 0u) << file;
        EXPECT_EQ(requests_of(tmdb("original", file)), 1) << file;
        EXPECT_EQ(requests_of(tmdb("w300", file)), 2) << file;
    }
    // A poster has no smaller size to fall back to.
    const auto poster = tmdb("original", "poster.jpg");
    serve(tmdb("w342", "poster.jpg"), jpeg_like(5 * mib));
    serve(tmdb("w300", "poster.jpg"), png_picture(30, 45));
    Uploads uploads = 0, released = 0;
    ptv::ArtService cache;
    configure(cache, uploads, released);
    ask(cache, {{poster, ArtRole::poster}},
        [&] { return cache.failures().find(tmdb("w342", "poster.jpg")) != nullptr; });
    ask_times(cache, {{poster, ArtRole::poster}}, 20);
    EXPECT_EQ(cache.failures().find(tmdb("w342", "poster.jpg"))->cls, FetchClass::too_large);
    EXPECT_EQ(requests_of(tmdb("w300", "poster.jpg")), 0);
    EXPECT_EQ(uploads, 0u);
}

TEST_F(ArtFetch, AHeaderStillThatDoesNotDecodeFallsBackToTheRowSize)
{
    const auto asked = tmdb("w780", "broken.jpg");
    serve(tmdb("original", "broken.jpg"), jpeg_like(100 * 1024)); // sized, and not a picture
    serve(tmdb("w300", "broken.jpg"), png_picture(30, 17));
    Uploads uploads = 0, released = 0;
    ptv::ArtService cache;
    configure(cache, uploads, released);
    ask(cache, {{asked, ArtRole::still_header}},
        [&] { return cache.find(asked, ArtRole::still_header).id != 0; });
    EXPECT_NE(cache.find(asked, ArtRole::still_header).id, 0u);
    ASSERT_NE(cache.failures().find(tmdb("original", "broken.jpg")), nullptr);
    EXPECT_EQ(cache.failures().find(tmdb("original", "broken.jpg"))->cls,
              FetchClass::decode_failed);
    EXPECT_EQ(requests_of(tmdb("w300", "broken.jpg")), 1);
}

TEST_F(ArtFetch, AHeaderStillWhoseRowSizeFailsTooWaitsForBoth)
{
    constexpr std::size_t mib = 1024u * 1024u;
    const auto asked = tmdb("w780", "both.jpg");
    serve(tmdb("original", "both.jpg"), jpeg_like(5 * mib));
    serve(tmdb("w300", "both.jpg"), jpeg_like(1000));
    Uploads uploads = 0, released = 0;
    ptv::ArtService cache;
    configure(cache, uploads, released);
    const std::vector<ptv::ArtWant> wants{{asked, ArtRole::still_header}};
    ask(cache, wants,
        [&] { return cache.failures().find(tmdb("w300", "both.jpg")) != nullptr; });
    ASSERT_NE(cache.failures().find(tmdb("original", "both.jpg")), nullptr);
    EXPECT_EQ(cache.failures().find(tmdb("original", "both.jpg"))->cls, FetchClass::too_large);
    ASSERT_NE(cache.failures().find(tmdb("w300", "both.jpg")), nullptr);
    EXPECT_EQ(cache.failures().find(tmdb("w300", "both.jpg"))->cls, FetchClass::decode_failed);
    // Neither is asked for again within its wait, and nothing shows.
    ask_times(cache, wants, 30);
    EXPECT_EQ(requests_of(tmdb("original", "both.jpg")), 1);
    EXPECT_EQ(requests_of(tmdb("w300", "both.jpg")), 1);
    EXPECT_EQ(requests_of(asked), 0);
    EXPECT_EQ(uploads, 0u);
}

TEST_F(ArtFetch, AHeaderStillWaitingOutAPassingFailureShowsTheRowSize)
{
    // An error page for the original: transient, a minute. w300 shows meanwhile.
    const auto asked = tmdb("w780", "busy.jpg");
    serve(tmdb("original", "busy.jpg"), bytes_of("<html>busy</html>"));
    serve(tmdb("w300", "busy.jpg"), png_picture(30, 17));
    Uploads uploads = 0, released = 0;
    ptv::ArtService cache;
    configure(cache, uploads, released);
    ask(cache, {{asked, ArtRole::still_header}},
        [&] { return cache.find(asked, ArtRole::still_header).id != 0; });
    EXPECT_NE(cache.find(asked, ArtRole::still_header).id, 0u);
    EXPECT_EQ(cache.failures().find(tmdb("original", "busy.jpg"))->cls, FetchClass::transient);
    EXPECT_EQ(requests_of(tmdb("original", "busy.jpg")), 1);
    EXPECT_EQ(requests_of(tmdb("w300", "busy.jpg")), 1);
}

TEST_F(ArtFetch, AMissingHeaderOriginalGoesBackToTheAskedAddress)
{
    const auto asked = tmdb("w780", "gone.jpg");
    serve(asked, png_picture(78, 44)); // the original is not served: 404
    serve(tmdb("w300", "gone.jpg"), png_picture(30, 17));
    Uploads uploads = 0, released = 0;
    ptv::ArtService cache;
    configure(cache, uploads, released);
    const std::vector<ptv::ArtWant> wants{{asked, ArtRole::still_header}};
    ask(cache, wants, [&] { return cache.find(asked, ArtRole::still_header).id != 0; });
    EXPECT_NE(cache.find(asked, ArtRole::still_header).id, 0u);
    EXPECT_EQ(cache.failures().find(tmdb("original", "gone.jpg"))->cls, FetchClass::not_found);
    cache.clear();
    ask(cache, wants, [&] { return cache.find(asked, ArtRole::still_header).id != 0; });
    EXPECT_NE(cache.find(asked, ArtRole::still_header).id, 0u);
    EXPECT_EQ(requests_of(tmdb("original", "gone.jpg")), 1);
    EXPECT_EQ(requests_of(asked), 2);
    EXPECT_EQ(requests_of(tmdb("w300", "gone.jpg")), 0);
}
