// ProsperoTV - The skeleton, the bar and its Cancel.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/progress.hpp"

#include "tv/widgets/focus.hpp"
#include "tv/widgets/tokens.hpp"

#include <algorithm>
#include <cmath>

namespace ptv::widgets
{
namespace
{
constexpr float kButtonH = 64.0f;
constexpr float kButtonPad = 40.0f;
constexpr float kSweep = 1.6f;   // seconds for the endless bar's run across
constexpr float kRunner = 0.3f;  // its share of the bar
} // namespace

void ProgressHold::follow(std::optional<std::uint64_t> job_started)
{
    if (job_started == job_)
        return;
    job_ = job_started;
    most_ = 0;
    fraction_ = 0.0f;
}

std::uint64_t ProgressHold::take(std::optional<std::uint64_t> job_started, std::uint64_t value)
{
    follow(job_started);
    most_ = std::max(most_, value);
    return most_;
}

float ProgressHold::take(std::optional<std::uint64_t> job_started, float fraction)
{
    follow(job_started);
    fraction_ = std::max(fraction_, std::clamp(fraction, 0.0f, 1.0f));
    return fraction_;
}

void draw_bar(gfx::DrawList &list, const Rect &r, std::optional<float> fraction, float clock,
              bool reduce_motion)
{
    const float radius = r.h * 0.5f;
    list.rounded_rect(r, radius, tone::s2);
    if (fraction)
    {
        const float w = r.w * std::clamp(*fraction, 0.0f, 1.0f);
        if (w > 0.0f)
            list.rounded_rect({r.x, r.y, std::max(w, r.h), r.h}, radius, tone::accent);
        return;
    }
    // Unknown size: a runner crosses the bar; under reduce motion it rests at the start.
    const float run = r.w * kRunner;
    const float phase = reduce_motion ? 0.0f : std::fmod(clock / kSweep, 1.0f);
    const float x0 = std::max(r.x, r.x - run + phase * (r.w + run));
    const float x1 = std::min(r.x + r.w, r.x - run + phase * (r.w + run) + run);
    if (x1 - x0 > 1.0f)
        list.rounded_rect({x0, r.y, x1 - x0, r.h}, radius, tone::accent);
}

void draw_skeleton(gfx::DrawList &list, Rect origin, int columns, int rows, float gap,
                   float clock, bool reduce_motion)
{
    // One slow shine over every block: no flashing, and still under reduce motion.
    const float shine =
        reduce_motion ? 0.0f : 0.5f + 0.5f * std::sin(clock * 6.2832f / motion::shimmer);
    const Color block = gfx::mix(tone::skeleton_block, tone::skeleton_shine, shine);
    for (int row = 0; row < rows; ++row)
        for (int column = 0; column < columns; ++column)
        {
            const Rect r{origin.x + column * (origin.w + gap), origin.y + row * (origin.h + gap),
                         origin.w, origin.h};
            list.rounded_rect(r, metric::radius, tone::skeleton_base);
            list.rounded_rect({r.x + 16, r.y + r.h - 40, r.w * 0.6f, 14}, 7, block);
        }
}

Rect draw_pill_button(gfx::DrawList &list, const ui::Fonts &fonts, float cx, float top,
                      std::string_view label, bool focused, float pop)
{
    const float w = fonts.semibold.font->measure(label, metric::body) + 2.0f * kButtonPad;
    const Rect r{cx - w * 0.5f, top, w, kButtonH};
    if (focused)
        draw_focus(list, r, r.h * 0.5f, FocusKind::small, pop);
    list.rounded_rect(r, r.h * 0.5f, focused ? tone::cream : tone::s2);
    if (!focused)
        list.bordered_rect(r, r.h * 0.5f, kClear, metric::border, tone::line);
    ui::text(list, fonts.semibold, std::string(label), r.cx(), baseline_for(r.cy(), metric::body),
             metric::body, focused ? tone::ink : tone::cream, gfx::Align::center);
    return r;
}

float draw_progress(gfx::DrawList &list, const ui::Fonts &fonts, float cx, float top,
                    const ProgressView &view, float clock, bool reduce_motion, float pop)
{
    float y = top;
    ui::text(list, fonts.semibold, view.label, cx, baseline_for(y + 18, metric::body),
             metric::body, tone::cream, gfx::Align::center);
    y += 52;
    draw_bar(list, {cx - kProgressWidth * 0.5f, y, kProgressWidth, kProgressBar}, view.fraction,
             clock, reduce_motion);
    y += kProgressBar + 18;
    if (!view.detail.empty())
    {
        ui::text(list, fonts.regular, view.detail, cx, baseline_for(y + 14, metric::secondary),
                 metric::secondary, tone::muted, gfx::Align::center);
        y += 40;
    }
    if (!view.cancel.empty())
    {
        y += 16;
        y += draw_pill_button(list, fonts, cx, y, view.cancel, view.focused, pop).h;
    }
    return y - top;
}

} // namespace ptv::widgets
