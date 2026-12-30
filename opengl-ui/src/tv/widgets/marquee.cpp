// ProsperoTV - Long text in a row.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/marquee.hpp"

#include "tv/widgets/tokens.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace ptv::widgets
{

void Marquee::focus(std::string_view key)
{
    if (key == key_)
        return;
    key_ = key;
    elapsed_ = 0.0f;
}

void Marquee::update(float dt, bool reduce_motion)
{
    reduce_motion_ = reduce_motion;
    elapsed_ = reduce_motion ? 0.0f : elapsed_ + dt;
}

float Marquee::offset(float overflow) const
{
    if (reduce_motion_ || overflow <= 0.0f)
        return 0.0f;
    // Wait, travel, rest at the end; then from the start again, kLoops times.
    const float travel = overflow / motion::marquee_speed;
    const float period = 2.0f * motion::marquee_delay + travel;
    if (elapsed_ >= static_cast<float>(kLoops) * period)
        return 0.0f;
    const float at = std::fmod(elapsed_, period) - motion::marquee_delay;
    return at <= 0.0f ? 0.0f : std::min(at, travel) * motion::marquee_speed;
}

bool starts_rtl(std::string_view text)
{
    for (std::size_t at = 0; at < text.size();)
    {
        const std::uint32_t code = gfx::next_codepoint(text, &at);
        if ((code >= 0x0590 && code <= 0x08FF) || (code >= 0xFB1D && code <= 0xFDFF) ||
            (code >= 0xFE70 && code <= 0xFEFF))
            return true;
        if ((code >= 'A' && code <= 'Z') || (code >= 'a' && code <= 'z') ||
            (code >= 0xC0 && code < 0x0590))
            return false;
    }
    return false;
}

namespace
{
bool cjk(std::uint32_t code)
{
    return (code >= 0x2E80 && code <= 0x9FFF) || (code >= 0xAC00 && code <= 0xD7AF) ||
           (code >= 0xF900 && code <= 0xFAFF) || (code >= 0xFF00 && code <= 0xFFEF) ||
           (code >= 0x20000 && code <= 0x2FFFF);
}

std::uint32_t last_code(std::string_view text)
{
    std::size_t at = text.size();
    while (at > 0 && (static_cast<unsigned char>(text[at - 1]) & 0xC0) == 0x80)
        --at;
    if (at > 0)
        --at;
    return at < text.size() ? gfx::next_codepoint(text, &at) : 0;
}
} // namespace

std::string join_lines(const std::vector<std::string> &lines, std::size_t from)
{
    std::string joined;
    for (std::size_t i = from; i < lines.size(); ++i)
    {
        if (!joined.empty() && !lines[i].empty())
        {
            std::size_t at = 0;
            if (!cjk(last_code(joined)) && !cjk(gfx::next_codepoint(lines[i], &at)))
                joined += ' ';
        }
        joined += lines[i];
    }
    return joined;
}

int draw_long_text(gfx::DrawList &list, const ui::FontRef &face, std::string_view text, float x,
                   float baseline, float size, float width, Color color, const Marquee *marquee,
                   float line_height, bool two_lines)
{
    const float wide = face.measure(text, size);
    if (marquee == nullptr || wide <= width || (marquee->still() && !two_lines))
    {
        ui::text(list, face, face.font->fit(text, size, width), x, baseline, size, color);
        return 1;
    }
    if (marquee->still())
    {
        const std::vector<std::string> lines = face.font->wrap(text, size, width);
        const float step = line_height > 0.0f ? line_height : size * 1.25f;
        ui::text(list, face, lines.empty() ? std::string() : lines[0], x, baseline, size, color);
        if (lines.size() < 2)
            return 1;
        ui::text(list, face, face.font->fit(join_lines(lines, 1), size, width), x, baseline + step,
                 size, color);
        return 2;
    }
    // The text starts where its own direction starts: against the list's, from the far side.
    const float overflow = wide - width;
    const float moved = marquee->offset(overflow);
    const bool against = starts_rtl(text) != (list.rtl_width() > 0.0f);
    const bool start_cut = moved > 0.5f, end_cut = moved < overflow - 0.5f;
    const bool left_cut = against ? end_cut : start_cut;
    const bool right_cut = against ? start_cut : end_cut;
    const auto draw = [&](float from, float to, float alpha)
    {
        if (to <= from)
            return;
        list.push_clip({from, baseline - size * 1.1f, to - from, size * 1.5f});
        list.push_opacity(alpha);
        if (against)
            ui::text(list, face, text, x + width + moved, baseline, size, color, gfx::Align::right);
        else
            ui::text(list, face, text, x - moved, baseline, size, color);
        list.pop_opacity();
        list.pop_clip();
    };
    // A cut edge fades out over a few steps instead of slicing a letter.
    constexpr int kSteps = 4;
    const float fade = std::min(size, width * 0.15f);
    const float strip = fade / static_cast<float>(kSteps);
    const float inner_left = x + (left_cut ? fade : 0.0f);
    const float inner_right = x + width - (right_cut ? fade : 0.0f);
    draw(inner_left, inner_right, 1.0f);
    for (int step = 0; step < kSteps; ++step)
    {
        const float alpha = (static_cast<float>(step) + 0.5f) / static_cast<float>(kSteps);
        if (left_cut)
            draw(x + strip * static_cast<float>(step), x + strip * static_cast<float>(step + 1),
                 alpha);
        if (right_cut)
            draw(x + width - strip * static_cast<float>(step + 1),
                 x + width - strip * static_cast<float>(step), alpha);
    }
    return 1;
}

} // namespace ptv::widgets
