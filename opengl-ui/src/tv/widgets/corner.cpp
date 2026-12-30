// ProsperoTV - The status corner.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/corner.hpp"

#include "tv/widgets/button.hpp"
#include "tv/widgets/tokens.hpp"

#include <algorithm>

namespace ptv::widgets
{
namespace
{
constexpr float kPad = 18.0f;  // from each end
constexpr float kMark = 20.0f; // the dot or spinner's box
constexpr float kGap = 12.0f;

// A long word in a short header steps down a size before it is cut.
float text_size(const ui::Fonts &fonts, const CornerView &view, float width)
{
    return fonts.semibold.font->measure(view.text, kCornerText) <= corner_text_room(width)
               ? kCornerText
               : kCornerTextSmall;
}
} // namespace

float corner_text_room(float width)
{
    return std::min(width, kCornerMaxWidth) - 2.0f * kPad - kMark - kGap;
}

bool corner_fits(const ui::Fonts &fonts, const CornerView &view, float width)
{
    return fonts.semibold.font->measure(view.text, kCornerTextSmall) <= corner_text_room(width);
}

Rect corner_rect(const ui::Fonts &fonts, const CornerView &view, float end, float cy, float width)
{
    const float size = text_size(fonts, view, width);
    const float text =
        std::min(fonts.semibold.font->measure(view.text, size), corner_text_room(width));
    const float w = 2.0f * kPad + kMark + kGap + text;
    return {end - w, cy - kCornerHeight * 0.5f, w, kCornerHeight};
}

void draw_corner(gfx::DrawList &list, const ui::Fonts &fonts, const CornerView &view, float end,
                 float cy, float clock, bool reduce_motion, float width)
{
    if (view.text.empty() || !corner_fits(fonts, view, width))
        return; // never an empty or cut pill
    const Rect r = corner_rect(fonts, view, end, cy, width);
    // Problem text sits on s1 or s2 only (3e): s1 here.
    list.rounded_rect(r, r.h * 0.5f, tone::s1);
    list.bordered_rect(r, r.h * 0.5f, kClear, metric::border, tone::line);
    const float mark = r.x + kPad + kMark * 0.5f;
    if (view.problem)
        list.circle(mark, cy, 6.0f, tone::bad);
    else
        draw_busy(list, mark, cy, 9.0f, tone::muted, clock, reduce_motion);
    const float size = text_size(fonts, view, width);
    const std::string words = fonts.semibold.font->fit(view.text, size, corner_text_room(width));
    ui::text(list, fonts.semibold, words, r.x + kPad + kMark + kGap, baseline_for(cy, size), size,
             tone::muted);
}

} // namespace ptv::widgets
