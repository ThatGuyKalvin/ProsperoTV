// ProsperoTV - The live preview's stand-in for the player: its controls over a plain picture.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/playback_osd.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace live
{

// There is no player and no video on a PC. This answers the real playback controls
// (tv/playback_osd) with an invented clock and invented tracks, so that they can be worked on:
// time passes, and pause, seeking, speed, the menu and the channel list act on it.
class Player
{
  public:
    Player(ptv::Model &model, const ptv::PlayRequest &request, const ptv::Settings &settings,
           const std::string &fonts_dir);

    // One frame of the controller. False once playback has ended, for any reason.
    bool update(const ptv::InputFrame &input, std::span<const hui::PadSample> samples, float dt);
    // Puts the controls over `background` (both RGBA, the bottom row first). False when nothing
    // changed since the last time.
    bool compose(const std::vector<std::uint8_t> &background, int width, int height,
                 std::vector<std::uint8_t> &pixels);

    ptv::PlaybackOsd &controls()
    {
        return osd_;
    }
    std::uint64_t position_us() const
    {
        return position_;
    }
    std::uint64_t duration_us() const
    {
        return live_ ? 0 : kDuration;
    }
    bool completed() const
    {
        return completed_;
    }

  private:
    static constexpr std::uint64_t kSecond = 1000000;
    static constexpr std::uint64_t kDuration = 95 * 60 * kSecond;
    static constexpr std::uint64_t kHistory = 30 * 60 * kSecond; // how far live TV goes back

    void publish();
    int control(int action);
    bool act(int action);

    ptv::Model &model_;
    ptv::PlaybackOsd osd_;
    const bool live_;
    bool paused_ = false, completed_ = false, composed_ = false, r2_armed_ = false;
    std::uint64_t position_ = 0, latest_ = 0;
    unsigned speed_ = 100;
    iptv_player_audio_state_t audio_{};
    iptv::SubtitleState subtitles_;
    // The screen's planes as the console's presenter hands them over: colour, then coverage.
    std::vector<std::uint8_t> color_, mask_;
};

} // namespace live
