// ProsperoTV - The live preview's stand-in for the player: its controls over a plain picture.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "live_player.hpp"

#include "iptv_input.h"
#include "tv/platform.hpp"

#include <algorithm>
#include <cstdio>

namespace live
{

namespace
{

constexpr unsigned kWidth = 1920, kHeight = 1080, kRows = 1088;
constexpr std::size_t kLuma = std::size_t(kWidth) * kRows;

void clear(std::vector<std::uint8_t> &plane)
{
    plane.assign(kLuma * 3 / 2, 128);
    std::fill_n(plane.begin(), kLuma, std::uint8_t(16));
}

} // namespace

Player::Player(ptv::Model &model, const ptv::PlayRequest &request, const ptv::Settings &settings,
               const std::string &fonts_dir)
    : model_(model), osd_(model, request, settings), live_(request.live),
      position_(request.live ? 0 : std::min(request.start_position_us, kDuration - kSecond))
{
    (void)osd_.load_fonts(fonts_dir);
    clear(color_);
    clear(mask_);
    const auto track = [&](unsigned pid, unsigned type, const char *title, const char *language)
    {
        const unsigned at = audio_.count++;
        audio_.tracks[at].pid = pid;
        audio_.tracks[at].stream_type = type;
        std::snprintf(audio_.titles[at], sizeof(audio_.titles[at]), "%s", title);
        std::snprintf(audio_.languages[at], sizeof(audio_.languages[at]), "%s", language);
    };
    track(1, 0x0f, "Demo stereo", "eng");
    track(2, 0x81, "Demo surround", "deu");
    audio_.selected_pid = 1;
    for (unsigned id = 1; id <= 2; ++id)
    {
        iptv::SubtitleTrackInfo info;
        info.id = id;
        info.title = id == 1 ? "Demo subtitles" : "Demo subtitles, full";
        info.language = "eng";
        info.hearing_impaired = id == 2;
        subtitles_.tracks.push_back(std::move(info));
    }
}

// What the player would report about itself.
void Player::publish()
{
    osd_.set_audio_state(audio_);
    osd_.set_subtitle_state(subtitles_);
    if (live_)
    {
        iptv_player_live_state_t state{};
        state.available = 1;
        state.first_us = latest_ > kHistory ? latest_ - kHistory : 0;
        state.last_us = latest_;
        state.position_us = position_;
        state.paused = paused_;
        osd_.set_live_state(state);
        return;
    }
    iptv_player_media_state_t state{};
    state.available = state.seekable = state.presented = 1;
    state.position_us = position_;
    state.duration_us = kDuration;
    state.paused = paused_;
    state.speed_percent = speed_;
    osd_.set_media_state(state);
    osd_.set_paused(paused_);
}

int Player::control(int action)
{
    publish();
    const int handled = osd_.input(action, ptv::platform::monotonic_us());
    if (const auto position = osd_.take_media_seek())
        position_ = std::min(*position, kDuration - 1);
    if (const auto speed = osd_.take_media_speed())
        speed_ = *speed;
    if (const auto paused = osd_.take_media_pause())
        paused_ = *paused;
    if (const auto delay = osd_.take_audio_delay())
        audio_.delay_ms = *delay;
    if (const auto selected = osd_.take_audio_selection())
    {
        audio_.disabled = *selected == 0;
        if (*selected != 0)
            audio_.selected_pid = *selected;
    }
    if (const auto selected = osd_.take_subtitle_selection())
        subtitles_.selected = *selected;
    (void)osd_.take_picture_selection();
    return handled;
}

// As the player's own control loop (src/iptv_player.cpp): what the controls leave, it acts on.
bool Player::act(int action)
{
    const int handled = control(action);
    if (handled == 1)
        return true;
    if (handled == 2)
        return false;
    switch (action)
    {
    case IPTV_INPUT_CROSS:
    case IPTV_INPUT_PLAY_PAUSE:
        paused_ = !paused_;
        return true;
    case IPTV_INPUT_GO_LIVE:
    case IPTV_INPUT_PAD_R2:
        if (live_)
            position_ = latest_;
        return true;
    case IPTV_INPUT_LEFT:
        if (live_)
            position_ = std::max(position_ > 30 * kSecond ? position_ - 30 * kSecond : 0,
                                 latest_ > kHistory ? latest_ - kHistory : 0);
        return true;
    case IPTV_INPUT_RIGHT:
        if (live_)
            position_ = std::min(position_ + 30 * kSecond, latest_);
        return true;
    default:
        return action != IPTV_INPUT_CIRCLE && action != IPTV_INPUT_OPTIONS;
    }
}

bool Player::update(const ptv::InputFrame &input, std::span<const hui::PadSample> samples, float dt)
{
    using hui::Action;
    using hui::Direction;
    const auto passed = static_cast<std::uint64_t>(static_cast<double>(dt) * 1e6);
    latest_ += passed;
    if (!paused_)
        position_ += passed * speed_ / 100;
    if (live_)
        position_ = std::clamp(position_, latest_ > kHistory ? latest_ - kHistory : 0, latest_);
    else if (position_ >= kDuration)
    {
        completed_ = true;
        return false;
    }

    const std::uint64_t now = ptv::platform::monotonic_us();
    const std::uint64_t sleep = model_.sleep_timer.deadline();
    if (model_.viewing_control() == 2 || (sleep != 0 && now >= sleep) || control(-1) == 2)
        return false;

    constexpr std::pair<Action, int> kButtons[] = {
        {Action::confirm, IPTV_INPUT_CROSS}, {Action::back, IPTV_INPUT_CIRCLE},
        {Action::west, IPTV_INPUT_SQUARE},   {Action::north, IPTV_INPUT_TRIANGLE},
        {Action::menu, IPTV_INPUT_OPTIONS},  {Action::page_prev, IPTV_INPUT_L1},
        {Action::page_next, IPTV_INPUT_R1},  {Action::touch, IPTV_INPUT_TOUCHPAD},
        {Action::jump_prev, IPTV_INPUT_L2},  {Action::jump_next, IPTV_INPUT_PAD_R2},
    };
    for (const auto &[button, action] : kButtons)
        if (input.is_pressed(button) && !act(action))
            return false;
    for (const hui::PadSample &sample : samples)
        if (iptv_input_r2_speed_press(&r2_armed_, sample.r2) && !act(IPTV_INPUT_PAD_R2_DEEP))
            return false;
    // There is a sample only when something changes; the console's come all the time.
    if (iptv_input_r2_speed_press(&r2_armed_, static_cast<unsigned>(input.trigger_r * 255.0f)) &&
        !act(IPTV_INPUT_PAD_R2_DEEP))
        return false;
    if (input.nav != Direction::none)
    {
        const int action = input.nav == Direction::up     ? IPTV_INPUT_UP
                           : input.nav == Direction::down ? IPTV_INPUT_DOWN
                           : input.nav == Direction::left ? IPTV_INPUT_LEFT
                                                          : IPTV_INPUT_RIGHT;
        if (!act(action))
            return false;
    }
    return true;
}

bool Player::compose(const std::vector<std::uint8_t> &background, int width, int height,
                     std::vector<std::uint8_t> &pixels)
{
    // The presenter's calls, in its order: what shows now, its painting, then the planes.
    (void)osd_.draw(nullptr, 0, kWidth, kHeight, kWidth, kHeight, 8, ptv::platform::monotonic_us());
    (void)control(-1);
    const int drawn = osd_.draw_screen(color_.data(), mask_.data(), color_.size(), kWidth, kRows,
                                       kWidth, kHeight, 8, 0);
    if ((drawn & 2) == 0 && composed_)
        return false;
    composed_ = true;
    pixels = background;
    if ((drawn & 1) == 0)
        return true;
    for (int row = 0; row < height; ++row)
    {
        const unsigned y = std::min(static_cast<unsigned>(row) * kHeight / unsigned(height), 1078u);
        std::uint8_t *out =
            pixels.data() + std::size_t(height - 1 - row) * static_cast<std::size_t>(width) * 4;
        for (int column = 0; column < width; ++column, out += 4)
        {
            const unsigned x =
                std::min(static_cast<unsigned>(column) * kWidth / unsigned(width), 1918u);
            const std::size_t at = std::size_t(y) * kWidth + x;
            const auto four = [&](const std::vector<std::uint8_t> &plane)
            {
                return static_cast<float>(plane[at] + plane[at + 1] + plane[at + kWidth] +
                                          plane[at + kWidth + 1]) /
                           4.0f -
                       16.0f;
            };
            const float covered = std::clamp(four(mask_) / 219.0f, 0.0f, 1.0f);
            if (covered == 0.0f)
                continue;
            // Limited-range BT.709, premultiplied.
            const std::size_t chroma = kLuma + std::size_t(y / 2) * kWidth + (x & ~1u);
            const float luma = four(color_) * 1.164384f;
            const float u = static_cast<float>(color_[chroma]) - 128.0f;
            const float v = static_cast<float>(color_[chroma + 1]) - 128.0f;
            const float rgb[3] = {luma + 1.792741f * v, luma - 0.213249f * u - 0.532909f * v,
                                  luma + 2.112402f * u};
            for (int i = 0; i < 3; ++i)
                out[i] = static_cast<std::uint8_t>(std::clamp(
                    static_cast<float>(out[i]) * (1.0f - covered) + rgb[i] + 0.5f, 0.0f, 255.0f));
        }
    }
    return true;
}

} // namespace live
