// ProsperoTV - Runs the real player against the stand-in console and provider.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "console.h"
#include "iptv_http.h"
#include "iptv_player.h"
#include "stream_server.h"

#include <condition_variable>
#include <deque>
#include <functional>
#include <gtest/gtest.h>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace player_test
{

// Timestamps of files begin at two seconds inside the player.
constexpr std::uint64_t kFileStart = 2000000;
constexpr std::uint64_t kFrame = 40000; // every fixture has 25 pictures a second

// Waits for a condition; false when it did not come true in a generous time on the PC's clock.
bool Until(const std::function<bool()> &condition, unsigned seconds = 30);

// The sample video build/player-tests/fixtures/<name>.
Bytes Fixture(const std::string &name);

class PlayerTest : public testing::Test
{
  protected:
    static constexpr std::uint64_t kSecond = 1000000;
    // How soon the player must have returned once the viewer leaves. Less than the five seconds
    // a request waits for data, and 0.8 seconds of the PC's time for a busy PC.
    static constexpr std::uint64_t kPromptly = 4 * kSecond;

    struct Options
    {
        bool live = false;
        bool reconnect = false; // what the app passes for live channels
        std::uint64_t start_us = 0;
        std::string authorization;
        iptv::http::PlaylistHeaders playlist_headers;
    };

    void SetUp() override;
    void TearDown() override;

    // Starts the player on its own thread, as the app does.
    void Play(const std::string &url, const Options &options);
    void Play(const std::string &url)
    {
        Play(url, Options{});
    }
    // Runs `action` where the app's own controls run: in the player's control callback.
    // False when the player ended first.
    bool Do(const std::function<void()> &action);
    // The viewer leaves (Circle), and the player returns.
    int Stop();
    // Waits for the player to return by itself. A player that never does fails the program.
    int Wait(unsigned seconds = 40);
    bool Running() const;

    bool WaitForPictures(std::size_t more);
    // Waits until a film shows this position or a later one.
    bool WaitForPosition(std::uint64_t position_us);
    // Runs `action`, which moves the timeline, and gives the first picture after the move:
    // decoded after the decoder's reset. Nothing when none comes.
    std::optional<console::Picture> FirstAfter(const std::function<void()> &action);
    // Waits for a picture of the player's second timeline: decoded after the first reset.
    bool WaitForSecondTimeline();
    // Every picture's data in a file, in the decoder's order: from playing it without faults.
    const std::vector<console::Unit> &Film(const std::string &name);

    // Lets this much of the console's time go by.
    static void Pass(std::uint64_t microseconds);

    static iptv_player_media_state_t Media();
    static iptv_player_live_state_t Live();
    static iptv_player_audio_state_t Audio();
    static int Seek(std::uint64_t position_us)
    {
        return iptv_player_seek_media(position_us);
    }

    StreamServer server;

  private:
    static int Controls(void *self, int action);

    std::thread thread_;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<std::function<void()>> actions_;
    unsigned done_ = 0, asked_ = 0;
    bool running_ = false;
    int result_ = 0;
};

// The units are a file's pictures one after another, whole and with none missing or repeated:
// every one matches `film`, the units a fault-free playback of the same file gave.
testing::AssertionResult SameUnits(const std::vector<console::Unit> &units,
                                   const std::vector<console::Unit> &film, std::size_t first = 0);
// The units follow each other as their film or channel has them, `kFrame` apart: none is missing
// or repeated. For one timeline; where a connection was replaced the channel jumps.
testing::AssertionResult Unbroken(const std::vector<console::Unit> &units);
// Pictures appear in order and without repeats, from this index on.
testing::AssertionResult InOrder(const std::vector<console::Picture> &pictures,
                                 std::size_t from = 0);

} // namespace player_test
