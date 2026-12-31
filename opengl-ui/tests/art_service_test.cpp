// ProsperoTV - The art service: its jobs, budget, uploads, candidates and teardown.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/art_service.hpp"
#include "tv/workers.hpp"
#include "host_platform.hpp"

#include <gtest/gtest.h>
#include <png.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace
{
using ptv::ArtPriority;
using ptv::ArtRole;
using Kind = ptv::ArtState::Kind;
using Clock = std::chrono::steady_clock;

constexpr std::size_t kLogo = 8 * 8 * 4; // an 8x8 logo's texture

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

// Counts reads, by key; stores nothing.
struct CountingPort final : ptv::ArtDiskPort
{
    std::optional<ptv::ArtBlob> get(std::string_view key, ArtRole, const ptv::jobs::Job &) override
    {
        const std::lock_guard lock(mutex);
        keys.emplace_back(key);
        return std::nullopt;
    }
    void put(std::string_view, ArtRole, const ptv::ArtBlob &, const ptv::jobs::Job &) override
    {
    }
    std::optional<ptv::ArtFail> failed(std::string_view, const ptv::jobs::Job &) override
    {
        return std::nullopt;
    }
    void fail_many(std::span<const ptv::ArtFailure>, const ptv::jobs::Job &) override
    {
    }
    std::optional<std::string> winner(std::string_view, ArtRole, const ptv::jobs::Job &) override
    {
        return std::nullopt;
    }
    void set_winner(std::string_view, ArtRole, std::string_view, const ptv::jobs::Job &) override
    {
    }
    void clear_source(std::uint64_t, const ptv::jobs::Job &) override
    {
    }
    std::vector<std::string> read()
    {
        const std::lock_guard lock(mutex);
        return keys;
    }
    long reads(const std::string &key)
    {
        const auto all = read();
        return std::count(all.begin(), all.end(), key);
    }
    std::mutex mutex;
    std::vector<std::string> keys;
};

class ArtService : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        host::reset();
        char pattern[] = "/tmp/prosperotv-art-service-XXXXXX";
        dir_ = mkdtemp(pattern);
        host::set_network(true, "", 0);
        host::set_unix_time(1000);
    }
    void TearDown() override
    {
        host::release_workers();
        for (const auto hold : holds_)
            host::release(hold);
        EXPECT_TRUE(soon([&] { return jobs_.alive() == 0; }));
        host::reset();
        std::filesystem::remove_all(dir_);
    }
    std::string serve(const std::string &name, unsigned width = 8, unsigned height = 8)
    {
        const auto url = "https://art.example.test/" + name + ".png";
        const auto bytes = png_picture(width, height);
        const auto file = dir_ + "/" + name;
        std::ofstream(file, std::ios::binary)
            .write(reinterpret_cast<const char *>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
        host::set_network_response(url, file);
        return url;
    }
    void resume(ptv::ArtService &art)
    {
        art.resume(
            [this](const ptv::ImagePixels &pixels)
            {
                ++uploads_;
                widths_.push_back(pixels.width);
                return ++texture_;
            },
            [this](std::uint32_t) { ++released_; }, &jobs_);
    }
    unsigned hold(const char *point)
    {
        holds_.push_back(host::hold({"ptv-art", point}));
        return holds_.back();
    }
    static bool soon(const std::function<bool()> &done, int seconds = 10)
    {
        const auto until = Clock::now() + std::chrono::seconds(seconds);
        while (Clock::now() < until)
        {
            if (done())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return done();
    }
    // A frame each millisecond until `done`.
    static bool frames(ptv::ArtService &art, const std::vector<ptv::ArtWant> &wants,
                       const std::function<bool()> &done)
    {
        return soon(
            [&]
            {
                art.want_each(wants);
                return done();
            });
    }
    static bool shown(const ptv::ArtService &art, const std::vector<ptv::ArtWant> &wants)
    {
        return std::all_of(wants.begin(), wants.end(), [&](const ptv::ArtWant &want)
                           { return art.find(want.url, want.role).id != 0; });
    }
    static long starts()
    {
        const auto passed = host::checkpoints_passed();
        return std::count_if(passed.begin(), passed.end(), [](const host::Pass &pass)
                             { return pass.job == "ptv-art" && pass.point == "start"; });
    }
    static long requests_of(const std::string &url)
    {
        const auto urls = host::art_connections().urls;
        return std::count(urls.begin(), urls.end(), url);
    }
    unsigned held_count() const
    {
        return static_cast<unsigned>(
            std::count_if(holds_.begin(), holds_.end(), [](unsigned h) { return host::held(h); }));
    }
    unsigned stopping() const
    {
        return jobs_.view().stopping(ptv::jobs::JobClass::art);
    }
    unsigned running() const
    {
        return jobs_.view().running(ptv::jobs::JobClass::art);
    }

    ptv::jobs::Scheduler jobs_{nullptr};
    std::string dir_;
    std::vector<unsigned> holds_;
    unsigned uploads_ = 0, released_ = 0;
    std::uint32_t texture_ = 0;
    std::vector<int> widths_;
};

ptv::ArtWant visible(const std::string &url)
{
    return {url, ArtRole::logo, ArtPriority::visible};
}

TEST_F(ArtService, FocusedThenVisibleThenPrefetch)
{
    const auto p1 = serve("p1"), v1 = serve("v1"), f = serve("f"), v2 = serve("v2"),
               p2 = serve("p2");
    auto port = std::make_shared<CountingPort>();
    ptv::ArtService art;
    art.set_port(port);
    resume(art);
    std::vector<unsigned> held;
    for (int i = 0; i < 3; ++i)
        held.push_back(hold("network.transfer"));
    const std::vector<ptv::ArtWant> wants{{p1, ArtRole::logo, ArtPriority::prefetch},
                                          visible(v1),
                                          {f, ArtRole::logo, ArtPriority::focused},
                                          visible(v2),
                                          {p2, ArtRole::logo, ArtPriority::prefetch}};
    art.want_each(wants);
    ASSERT_TRUE(soon(
        [&] {
            return std::all_of(held.begin(), held.end(), [](unsigned h) { return host::held(h); });
        }));
    const auto first = port->read();
    EXPECT_EQ(std::set<std::string>(first.begin(), first.end()),
              (std::set<std::string>{f, v1, v2}));
    for (const auto h : held)
        host::release(h);
    ASSERT_TRUE(frames(art, wants, [&] { return shown(art, wants); }));
    EXPECT_EQ(port->read().size(), 5u);
}

TEST_F(ArtService, AtMostThreeUncancelledJobs)
{
    std::vector<ptv::ArtWant> wants;
    for (int i = 0; i < 6; ++i)
    {
        wants.push_back(visible(serve("logo" + std::to_string(i))));
        hold("network.transfer");
    }
    ptv::ArtService art;
    resume(art);
    ASSERT_TRUE(frames(art, wants, [&] { return held_count() == 3; }));
    for (int i = 0; i < 20; ++i)
        art.want_each(wants);
    EXPECT_EQ(held_count(), 3u);
    EXPECT_EQ(starts(), 3);
    EXPECT_EQ(running(), 3u);
    for (const auto h : holds_)
        host::release(h);
    ASSERT_TRUE(frames(art, wants, [&] { return shown(art, wants); }));
    EXPECT_EQ(starts(), 6);
}

TEST_F(ArtService, CancelledJobsDoNotBlockTheNewFocus)
{
    const auto a = serve("a"), b = serve("b"), c = serve("c"), f = serve("f"), g = serve("g");
    ptv::ArtService art;
    resume(art);
    const auto ha = hold("network.transfer");
    const auto hb = hold("network.transfer"), hc = hold("network.transfer");
    art.want_each({visible(a), visible(b), visible(c)});
    ASSERT_TRUE(soon([&] { return host::held(ha) && host::held(hb) && host::held(hc); }));
    // Scrolled on: the three are let go, and the focus starts beside them.
    const auto hf = hold("network.transfer");
    art.want_each({{f, ArtRole::logo, ArtPriority::focused}});
    ASSERT_TRUE(soon([&] { return host::held(hf); }));
    EXPECT_EQ(stopping(), 3u);
    EXPECT_EQ(running(), 1u);
    // Four alive in all: the next waits for one of them to end.
    const auto hg = hold("network.transfer");
    for (int i = 0; i < 30; ++i)
    {
        art.want_each({{g, ArtRole::logo, ArtPriority::focused}});
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(stopping(), 4u);
    EXPECT_FALSE(host::held(hg));
    host::release(ha);
    const std::vector<ptv::ArtWant> next{{g, ArtRole::logo, ArtPriority::focused}};
    ASSERT_TRUE(frames(art, next, [&] { return host::held(hg); }));
    host::release(hg);
    ASSERT_TRUE(frames(art, next, [&] { return shown(art, next); }));
}

TEST_F(ArtService, ScrollingAwayCancelsWithoutWaiting)
{
    const auto a = serve("a"), b = serve("b");
    ptv::ArtService art;
    resume(art);
    const auto held = hold("network.transfer");
    art.want_each({visible(a)});
    ASSERT_TRUE(soon([&] { return host::held(held); }));
    const auto from = Clock::now();
    art.want_each({visible(b)});
    EXPECT_LT(Clock::now() - from, std::chrono::milliseconds(500));
    EXPECT_TRUE(host::held(held)); // it returned while the job was held
    EXPECT_EQ(stopping(), 1u);
    ASSERT_TRUE(frames(art, {visible(b)}, [&] { return art.find(b, ArtRole::logo).id != 0; }));
    host::release(held);
    ASSERT_TRUE(soon([&] { return jobs_.alive() == 0; }));
    art.want_each({visible(b)});
    EXPECT_EQ(art.find(a, ArtRole::logo).id, 0u); // let go: nothing taken in
    EXPECT_EQ(uploads_, 1u);
}

TEST_F(ArtService, TheBudgetEvictsLruButNeverVisible)
{
    const auto x = serve("x"), b = serve("b"), a = serve("a"), c = serve("c");
    // Three textures and the pixels of two in view.
    ptv::ArtService art(5 * kLogo);
    resume(art);
    for (const auto &url : {x, b, a})
        ASSERT_TRUE(frames(art, {visible(url)}, [&] { return art.find(url, ArtRole::logo).id; }));
    EXPECT_EQ(released_, 0u);
    const std::vector<ptv::ArtWant> wants{visible(a), visible(c)};
    ASSERT_TRUE(frames(art, wants, [&] { return shown(art, wants); }));
    EXPECT_EQ(released_, 1u);
    EXPECT_EQ(art.find(x, ArtRole::logo).id, 0u); // the least recently wanted
    EXPECT_NE(art.find(b, ArtRole::logo).id, 0u);
    EXPECT_LE(art.texture_bytes() + art.kept_bytes(), 5 * kLogo);
}

TEST_F(ArtService, AllPinnedWaitsInsteadOfOverrunning)
{
    const auto a = serve("a"), b = serve("b"), c = serve("c");
    ptv::ArtService art(4 * kLogo); // two in view, with their pixels
    resume(art);
    // c arrives last, whatever the threads do.
    const auto held = hold("decode");
    art.want_each({visible(c)});
    ASSERT_TRUE(soon([&] { return host::held(held); }));
    const std::vector<ptv::ArtWant> wants{visible(a), visible(b), visible(c)};
    ASSERT_TRUE(frames(art, wants, [&]
                       { return art.find(a, ArtRole::logo).id && art.find(b, ArtRole::logo).id; }));
    host::release(held);
    ASSERT_TRUE(frames(art, wants, [&] { return jobs_.alive() == 0; }));
    for (int i = 0; i < 20; ++i)
        art.want_each(wants);
    EXPECT_EQ(art.state(c, ArtRole::logo).kind, Kind::waiting);
    EXPECT_EQ(uploads_, 2u);
    EXPECT_EQ(released_, 0u);
    EXPECT_EQ(art.texture_bytes() + art.kept_bytes(), 4 * kLogo);
    EXPECT_EQ(requests_of(c), 1); // arrived, and waits: not fetched again
    // Out of view, a picture makes room.
    const std::vector<ptv::ArtWant> later{visible(b), visible(c)};
    ASSERT_TRUE(frames(art, later, [&] { return shown(art, later); }));
    EXPECT_EQ(art.find(a, ArtRole::logo).id, 0u);
    EXPECT_EQ(requests_of(c), 1);
}

TEST_F(ArtService, AHigherPriorityPushesOutALowerOneThatArrivedFirst)
{
    const auto f = serve("f"), v = serve("v"), p = serve("p");
    ptv::ArtService art(5 * kLogo);
    resume(art);
    const auto held = hold("decode");
    const std::vector<ptv::ArtWant> wants{{f, ArtRole::logo, ArtPriority::focused},
                                          visible(v),
                                          {p, ArtRole::logo, ArtPriority::prefetch}};
    art.want_each({wants.front()});
    ASSERT_TRUE(soon([&] { return host::held(held); }));
    ASSERT_TRUE(frames(art, wants, [&]
                       { return art.find(v, ArtRole::logo).id && art.find(p, ArtRole::logo).id; }));
    EXPECT_EQ(art.kept_bytes(), 2 * kLogo); // both with their pixels
    host::release(held);
    ASSERT_TRUE(frames(art, wants, [&] { return art.find(f, ArtRole::logo).id != 0; }));
    // The prefetch's pixels go first; its texture, and the rest, stay.
    EXPECT_EQ(released_, 0u);
    EXPECT_TRUE(shown(art, wants));
    EXPECT_EQ(art.texture_bytes(), 3 * kLogo);
    EXPECT_EQ(art.kept_bytes(), 2 * kLogo);
    art.suspend();
    EXPECT_EQ(art.kept_bytes(), 2 * kLogo); // the focus and the one in view
}

TEST_F(ArtService, APrefetchScrolledIntoViewComesBackWithoutAFetch)
{
    const auto a = serve("a"), p = serve("p");
    auto port = std::make_shared<CountingPort>();
    ptv::ArtService art;
    art.set_port(port);
    resume(art);
    const std::vector<ptv::ArtWant> ahead{visible(a), {p, ArtRole::logo, ArtPriority::prefetch}};
    ASSERT_TRUE(frames(art, ahead, [&] { return shown(art, ahead) && jobs_.alive() == 0; }));
    const std::vector<ptv::ArtWant> wants{visible(a), visible(p)};
    art.want_each(wants);
    art.suspend();
    EXPECT_EQ(art.kept_bytes(), 2 * kLogo);
    resume(art);
    art.want_each(wants);
    EXPECT_TRUE(shown(art, wants));
    for (const auto &url : {a, p})
    {
        EXPECT_EQ(port->reads(url), 1) << url;
        EXPECT_EQ(requests_of(url), 1) << url;
    }
}

TEST_F(ArtService, AtPosterSizesTheRowAheadKeepsItsPixels)
{
    // A 5x2 grid of 300x450 posters scrolled down: the row behind, the view and the page ahead
    // wanted, as Window::wanted() has it. One job at a time, so the nearest rows arrive first.
    constexpr std::size_t kPoster = (300 * 450 + 96 * 144) * 4; // with its backdrop
    constexpr int kCount = 50;
    std::vector<std::string> urls;
    for (int i = 0; i < kCount; ++i)
        urls.push_back(serve("poster" + std::to_string(i), 300, 450));
    const auto window = [&](int row)
    {
        const int shown = row * 5;
        std::vector<ptv::ArtWant> wants{
            {urls[std::size_t(shown)], ArtRole::poster, ArtPriority::focused}};
        for (int i = std::max(shown - 5, 0); i < std::min(shown + 25, kCount); ++i)
            if (i != shown)
                wants.push_back(
                    {urls[std::size_t(i)], ArtRole::poster,
                     i >= shown && i < shown + 10 ? ArtPriority::visible : ArtPriority::prefetch});
        return wants;
    };
    ptv::ArtService art(ptv::ArtService::kBudgetBytes, ptv::ArtService::kJobReserveBytes);
    resume(art);
    const auto steady = [&](int row)
    {
        const auto wants = window(row);
        ASSERT_TRUE(frames(art, wants, [&] { return shown(art, wants) && jobs_.alive() == 0; }))
            << row;
        EXPECT_EQ(art.kept_bytes(), wants.size() * kPoster) << row; // every one wanted
    };
    // Played from here and back: the posters in view, with nothing downloaded.
    const auto play = [&](int row)
    {
        const auto wants = window(row);
        std::vector<long> before;
        for (int i = row * 5; i < row * 5 + 10; ++i)
            before.push_back(requests_of(urls[std::size_t(i)]));
        art.suspend();
        EXPECT_EQ(art.kept_bytes(), 10 * kPoster) << row;
        resume(art);
        const std::vector<ptv::ArtWant> in_view(wants.begin(), wants.begin() + 10);
        ASSERT_TRUE(frames(art, wants, [&] { return shown(art, in_view); })) << row;
        for (int i = 0; i < 10; ++i)
            EXPECT_EQ(requests_of(urls[std::size_t(row * 5 + i)]), before[std::size_t(i)])
                << row << " " << i;
    };
    steady(0);
    EXPECT_EQ(art.kept_bytes(), 25 * kPoster);
    art.want_each(window(1)); // down a row, and played at once
    play(1);
    steady(1);
    steady(2); // two rows down
    play(2);
    steady(3);
    steady(4);
    steady(5); // three rows down
    play(5);
}

TEST_F(ArtService, AtMostTwoUploadsPerFrame)
{
    const std::vector<ptv::ArtWant> wants{visible(serve("a")), visible(serve("b")),
                                          visible(serve("c"))};
    ptv::ArtService art;
    resume(art);
    art.want_each(wants);
    ASSERT_TRUE(soon([&] { return jobs_.alive() == 0; }));
    art.want_each(wants);
    EXPECT_EQ(uploads_, 2u);
    art.want_each(wants);
    EXPECT_EQ(uploads_, 3u);
    // The pictures kept across playback come back four at a time.
    art.suspend();
    resume(art);
    art.want_each(wants);
    EXPECT_EQ(uploads_, 6u);
    EXPECT_TRUE(shown(art, wants));
}

TEST_F(ArtService, AtMostTheUploadBytesPerFrame)
{
    // 300x450 posters with their backdrops: two are over kUploadBytesPerFrame.
    const std::vector<ptv::ArtWant> wants{
        {serve("a", 300, 450), ArtRole::poster, ArtPriority::visible},
        {serve("b", 300, 450), ArtRole::poster, ArtPriority::visible}};
    ptv::ArtService art;
    resume(art);
    art.want_each(wants);
    ASSERT_TRUE(soon([&] { return jobs_.alive() == 0; }));
    art.want_each(wants);
    EXPECT_EQ(uploads_, 2u); // the first picture and its backdrop
    art.want_each(wants);
    EXPECT_EQ(uploads_, 4u);
    EXPECT_TRUE(shown(art, wants));
}

TEST_F(ArtService, AFailedUploadWaitsAndTriesAgainFromItsPixels)
{
    const auto a = serve("a");
    ptv::ArtService art;
    bool fail = true;
    unsigned tries = 0;
    art.resume(
        [&](const ptv::ImagePixels &)
        {
            ++tries;
            return fail ? 0u : ++texture_;
        },
        [this](std::uint32_t) { ++released_; }, &jobs_);
    art.want_each({visible(a)});
    ASSERT_TRUE(soon([&] { return jobs_.alive() == 0; }));
    host::set_monotonic_us(1000000);
    for (int i = 0; i < 20; ++i)
        art.want_each({visible(a)});
    EXPECT_EQ(tries, 1u);
    EXPECT_EQ(art.state(a, ArtRole::logo).kind, Kind::waiting);
    EXPECT_EQ(art.texture_bytes(), 0u);
    EXPECT_EQ(art.kept_bytes(), kLogo);
    fail = false;
    host::set_monotonic_us(1000000 + ptv::ArtService::kUploadRetryUs);
    art.want_each({visible(a)});
    EXPECT_EQ(tries, 2u);
    EXPECT_NE(art.find(a, ArtRole::logo).id, 0u);
    EXPECT_EQ(art.texture_bytes(), kLogo);
    EXPECT_EQ(requests_of(a), 1);
    EXPECT_EQ(released_, 0u);
    host::set_monotonic_us(0);
}

TEST_F(ArtService, JobsStartOnlyWithinTheInFlightCap)
{
    std::vector<ptv::ArtWant> wants;
    for (int i = 0; i < 3; ++i)
    {
        wants.push_back(visible(serve("logo" + std::to_string(i))));
        hold("network.transfer");
    }
    ptv::ArtService art(ptv::ArtService::kBudgetBytes, 2 * ptv::ArtService::kJobReserveBytes);
    resume(art);
    ASSERT_TRUE(frames(art, wants, [&] { return held_count() == 2; }));
    for (int i = 0; i < 20; ++i)
        art.want_each(wants);
    EXPECT_EQ(starts(), 2);
    EXPECT_EQ(art.bytes(), 2 * ptv::ArtService::kJobReserveBytes);
    for (const auto h : holds_)
        host::release(h);
    ASSERT_TRUE(frames(art, wants, [&] { return shown(art, wants); }));
    EXPECT_EQ(starts(), 3);
}

TEST_F(ArtService, AppTeardownCancelsWithoutWaiting)
{
    const auto a = serve("a"), b = serve("b");
    ptv::ArtService art;
    resume(art);
    ASSERT_TRUE(frames(art, {visible(a)}, [&] { return art.find(a, ArtRole::logo).id; }));
    const auto held = hold("network.transfer");
    art.want_each({visible(a), visible(b)});
    ASSERT_TRUE(soon([&] { return host::held(held); }));
    const auto from = Clock::now();
    art.suspend(); // what ~App does
    EXPECT_LT(Clock::now() - from, std::chrono::milliseconds(500));
    EXPECT_TRUE(host::held(held));
    EXPECT_EQ(stopping(), 1u);
    EXPECT_EQ(released_, uploads_);
    EXPECT_EQ(art.texture_bytes(), 0u);
    EXPECT_EQ(art.kept_bytes(), kLogo); // the picture in view
    EXPECT_EQ(art.find(a, ArtRole::logo).id, 0u);
    host::release(held);
    ASSERT_TRUE(soon([&] { return jobs_.alive() == 0; }));
    art.want_each({visible(a), visible(b)}); // suspended: asks nothing
    EXPECT_EQ(uploads_, 1u);
    EXPECT_EQ(requests_of(b), 0); // let go before its download
}

TEST_F(ArtService, AJobEndingAfterTeardownWritesNothingFreed)
{
    const auto a = serve("a", 64, 64);
    auto art = std::make_unique<ptv::ArtService>();
    resume(*art);
    const auto held = hold("decode");
    art->want_each({visible(a)});
    ASSERT_TRUE(soon([&] { return host::held(held); }));
    EXPECT_GT(art->bytes(), 0u); // the download, counted while in flight
    art->suspend();
    art.reset(); // the service itself is gone; the job has its own slot
    host::release(held);
    ASSERT_TRUE(soon([&] { return jobs_.alive() == 0; }));
    EXPECT_EQ(uploads_, 0u);
}

TEST_F(ArtService, ReturnFromPlaybackRedrawsVisibleWithoutDisk)
{
    const auto a = serve("a"), b = serve("b"), c = serve("c"), p = serve("p");
    auto port = std::make_shared<CountingPort>();
    ptv::ArtService art;
    art.set_port(port);
    resume(art);
    const std::vector<ptv::ArtWant> wants{{a, ArtRole::logo, ArtPriority::focused},
                                          visible(b),
                                          visible(c),
                                          {p, ArtRole::logo, ArtPriority::prefetch}};
    ASSERT_TRUE(frames(art, wants, [&] { return shown(art, wants) && jobs_.alive() == 0; }));
    EXPECT_EQ(port->read().size(), 4u);
    art.suspend();
    EXPECT_EQ(art.kept_bytes(), 3 * kLogo); // the page ahead is not kept
    resume(art);
    const auto before = uploads_;
    art.want_each(wants);
    EXPECT_EQ(uploads_, before + 3); // the three kept, in one frame
    EXPECT_TRUE(art.find(a, ArtRole::logo).id && art.find(b, ArtRole::logo).id &&
                art.find(c, ArtRole::logo).id);
    ASSERT_TRUE(frames(art, wants, [&] { return shown(art, wants); }));
    for (const auto &url : {a, b, c})
    {
        EXPECT_EQ(port->reads(url), 1) << url;
        EXPECT_EQ(requests_of(url), 1) << url;
    }
    EXPECT_EQ(port->reads(p), 2);
}

TEST_F(ArtService, TriesCandidatesInOrderWithoutFlicker)
{
    const auto gone = std::string("https://art.example.test/gone.png");
    const auto second = serve("second", 16, 8);
    const std::vector<ptv::ArtCandidate> candidates{{gone}, {second}};
    const ptv::ArtRequest request{"item-1", ArtRole::logo, candidates, ArtPriority::focused};
    ptv::ArtService art;
    resume(art);
    ASSERT_TRUE(soon(
        [&]
        {
            art.want({&request, 1});
            const auto state = art.state("item-1", ArtRole::logo);
            EXPECT_NE(state.kind, Kind::missing);
            return state.kind == Kind::ok;
        }));
    EXPECT_EQ(starts(), 1); // both in one job
    ASSERT_EQ(widths_.size(), 1u);
    EXPECT_EQ(widths_.front(), 16);
    const auto urls = host::art_connections().urls;
    ASSERT_EQ(urls.size(), 2u);
    EXPECT_EQ(urls[0], gone);
    EXPECT_EQ(urls[1], second);
    // The first waits out its 404; the second is asked for straight away.
    art.clear();
    ASSERT_TRUE(soon(
        [&]
        {
            art.want({&request, 1});
            return art.state("item-1", ArtRole::logo).kind == Kind::ok;
        }));
    EXPECT_EQ(requests_of(gone), 1);
    EXPECT_EQ(requests_of(second), 2);
    // With every candidate failing, the group is missing.
    const std::vector<ptv::ArtCandidate> none{{gone}, {"https://art.example.test/none.png"}};
    const ptv::ArtRequest lost{"item-2", ArtRole::logo, none, ArtPriority::visible};
    ASSERT_TRUE(soon(
        [&]
        {
            art.want({&lost, 1});
            return art.state("item-2", ArtRole::logo).kind == Kind::missing;
        }));
}

TEST_F(ArtService, IdleSocketsCloseOnSuspend)
{
    const std::vector<ptv::ArtWant> wants{visible(serve("a")), visible(serve("b"))};
    ptv::ArtService art;
    resume(art);
    ASSERT_TRUE(frames(art, wants, [&] { return shown(art, wants) && jobs_.alive() == 0; }));
    const auto open = host::art_connections();
    EXPECT_GT(open.opened, open.closed); // kept for the next download
    art.suspend();
    const auto after = host::art_connections();
    EXPECT_EQ(after.opened, after.closed);
}
} // namespace
