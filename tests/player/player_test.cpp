// ProsperoTV - Runs the real player against the stand-in console and provider.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "player_test.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace player_test
{

namespace
{
void PrintLog()
{
    for (const auto &line : console::Log())
        std::fprintf(stderr, "  | %s\n", line.c_str());
}
} // namespace

bool Until(const std::function<bool()> &condition, unsigned seconds)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!condition())
    {
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

Bytes Fixture(const std::string &name)
{
    static std::map<std::string, Bytes> files;
    auto &file = files[name];
    if (!file)
        file = ReadFile("build/player-tests/fixtures/" + name);
    return file;
}

void PlayerTest::SetUp()
{
    console::Reset();
    iptv_player_set_controls(Controls, this);
    iptv_player_set_origin_aliases(nullptr, 0);
    iptv_player_set_quality(nullptr);
    iptv_player_set_auto_quality(0);
    iptv_player_set_sleep_deadline(0);
    iptv_player_set_initial_controls(0, 100, 0);
}

void PlayerTest::TearDown()
{
    if (Running())
        Stop();
    if (thread_.joinable())
        thread_.join();
    iptv_player_set_controls(nullptr, nullptr);
    std::remove(console::DataFile("iptv-last-receipt.txt").c_str());
    const auto held = console::Resources();
    EXPECT_EQ(held.video_decoders, 0);
    EXPECT_EQ(held.compute_queues, 0);
    EXPECT_EQ(held.sound_decoders, 0);
    EXPECT_EQ(held.sound_ports, 0);
    EXPECT_EQ(held.direct_memory, 0);
    EXPECT_EQ(held.mappings, 0);
    EXPECT_EQ(held.modules, 0);
    EXPECT_EQ(held.threads, 0);
    EXPECT_EQ(held.displays, 0);
    EXPECT_EQ(held.network_pools, 0);
    for (const auto &violation : console::Violations())
        ADD_FAILURE() << violation;
    if (HasFailure())
        PrintLog();
}

void PlayerTest::Play(const std::string &url, const Options &options)
{
    if (thread_.joinable())
        thread_.join();
    console::ShowTuningScreen();
    iptv_player_set_start_position(options.start_us);
    {
        const std::lock_guard lock(mutex_);
        running_ = true;
        done_ = asked_ = 0;
        actions_.clear();
    }
    thread_ = std::thread(
        [this, url, options]
        {
            iptv::http::RequestHeaders headers{"ProsperoTV-test"};
            headers.authorization =
                options.authorization.empty() ? nullptr : options.authorization.c_str();
            if (!options.playlist_headers.origin.empty())
                headers.playlist = &options.playlist_headers;
            const int result =
                iptv::run_player(url.c_str(), "Test", headers, 0, options.reconnect, options.live);
            const std::lock_guard lock(mutex_);
            result_ = result;
            running_ = false;
            changed_.notify_all();
        });
}

int PlayerTest::Controls(void *self, int action)
{
    auto &test = *static_cast<PlayerTest *>(self);
    if (action >= 0)
        return 0;
    std::unique_lock lock(test.mutex_);
    while (!test.actions_.empty())
    {
        const auto next = std::move(test.actions_.front());
        test.actions_.pop_front();
        lock.unlock();
        next();
        lock.lock();
        ++test.done_;
        test.changed_.notify_all();
    }
    return 0;
}

bool PlayerTest::Do(const std::function<void()> &action)
{
    std::unique_lock lock(mutex_);
    actions_.push_back(action);
    const auto ticket = ++asked_;
    const bool answered = changed_.wait_for(lock, std::chrono::seconds(30),
                                            [&] { return done_ >= ticket || !running_; });
    EXPECT_TRUE(answered) << "the player stopped asking its controls";
    return done_ >= ticket;
}

bool PlayerTest::Running() const
{
    const std::lock_guard lock(mutex_);
    return running_;
}

int PlayerTest::Wait(unsigned seconds)
{
    if (!Until([this] { return !Running(); }, seconds))
    {
        PrintLog();
        std::fprintf(stderr, "the player did not return within %u seconds\n", seconds);
        std::abort(); // its thread cannot be ended from here
    }
    thread_.join();
    return result_;
}

int PlayerTest::Stop()
{
    console::Press(IPTV_INPUT_CIRCLE);
    return Wait();
}

bool PlayerTest::WaitForPictures(std::size_t more)
{
    const auto wanted = console::PictureCount() + more;
    return Until([&] { return console::PictureCount() >= wanted || !Running(); }) &&
           console::PictureCount() >= wanted;
}

bool PlayerTest::WaitForPosition(std::uint64_t position_us)
{
    const auto shown = [&] { return console::LastPicture().pts_us >= kFileStart + position_us; };
    return Until([&] { return shown() || !Running(); }) && shown();
}

std::optional<console::Picture> PlayerTest::FirstAfter(const std::function<void()> &action)
{
    console::Picture before;
    std::optional<console::Picture> first;
    if (!Do(
            [&]
            {
                before = console::LastPicture();
                action();
            }))
        return first;
    Until(
        [&]
        {
            for (const auto &picture : console::Pictures())
                if (picture.decoder > before.decoder ||
                    (picture.decoder == before.decoder && picture.run > before.run))
                {
                    first = picture;
                    return true;
                }
            return !Running();
        });
    return first;
}

bool PlayerTest::WaitForSecondTimeline()
{
    const auto there = []
    {
        const auto pictures = console::Pictures();
        return !pictures.empty() && (pictures.back().decoder != pictures.front().decoder ||
                                     pictures.back().run != pictures.front().run);
    };
    return Until([&] { return there() || !Running(); }) && there();
}

const std::vector<console::Unit> &PlayerTest::Film(const std::string &name)
{
    static std::map<std::string, std::vector<console::Unit>> films;
    auto &film = films[name];
    if (film.empty())
    {
        Reply file;
        file.body = Fixture(name);
        server.on("/reference/" + name, file);
        Play(server.url("/reference/" + name));
        EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
        film = console::Units();
        console::Reset();
    }
    return film;
}

void PlayerTest::Pass(std::uint64_t microseconds)
{
    const auto later = console::Now() + microseconds;
    ASSERT_TRUE(Until([later] { return console::Now() >= later; }));
}

iptv_player_media_state_t PlayerTest::Media()
{
    iptv_player_media_state_t state{};
    iptv_player_media_state(&state);
    return state;
}
iptv_player_live_state_t PlayerTest::Live()
{
    iptv_player_live_state_t state{};
    iptv_player_live_state(&state);
    return state;
}
iptv_player_audio_state_t PlayerTest::Audio()
{
    iptv_player_audio_state_t state{};
    iptv_player_audio_state(&state);
    return state;
}

testing::AssertionResult SameUnits(const std::vector<console::Unit> &units,
                                   const std::vector<console::Unit> &film, std::size_t first)
{
    for (std::size_t i = 0; i < units.size(); ++i)
    {
        if (first + i >= film.size())
            return testing::AssertionFailure() << units.size() << " pictures, the film has only "
                                               << film.size() - first << " from there";
        if (units[i].hash != film[first + i].hash || units[i].pts_us != film[first + i].pts_us)
            return testing::AssertionFailure()
                   << "picture " << i << " is not the film's picture " << first + i << ": it has "
                   << units[i].pts_us << " us, expected " << film[first + i].pts_us << " us"
                   << (units[i].pts_us == film[first + i].pts_us ? " with other bytes" : "");
    }
    return testing::AssertionSuccess();
}

testing::AssertionResult Unbroken(const std::vector<console::Unit> &units)
{
    std::vector<std::uint64_t> times;
    for (const auto &unit : units)
        times.push_back(unit.pts_us);
    std::sort(times.begin(), times.end());
    // The last few may still miss the pictures that are decoded after them but shown before.
    for (std::size_t i = 1; i + 4 < times.size(); ++i)
    {
        const auto step = times[i] - times[i - 1];
        if (step + 100 < kFrame || step > kFrame + 100) // the 90 kHz clock rounds
            return testing::AssertionFailure() << "after the picture of " << times[i - 1]
                                               << " us comes the one of " << times[i] << " us";
    }
    return testing::AssertionSuccess();
}

testing::AssertionResult InOrder(const std::vector<console::Picture> &pictures, std::size_t from)
{
    for (std::size_t i = from + 1; i < pictures.size(); ++i)
        if (pictures[i].pts_us <= pictures[i - 1].pts_us)
            return testing::AssertionFailure()
                   << "the picture of " << pictures[i].pts_us << " us followed the one of "
                   << pictures[i - 1].pts_us << " us";
    return testing::AssertionSuccess();
}

} // namespace player_test
