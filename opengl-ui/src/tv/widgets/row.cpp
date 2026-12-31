// ProsperoTV - One row of a column: a source dot, a label and a chevron or check, in focus or not.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/row.hpp"

#include "tv/widgets/focus.hpp"
#include "tv/widgets/tokens.hpp"

namespace ptv::widgets
{

void draw_chevron(gfx::DrawList &list, float cx, float cy, Chevron chevron, Color color)
{
    constexpr float kHalf = 7.0f, kThick = 3.0f;
    if (chevron == Chevron::open)
    {
        list.line(cx - kHalf, cy - kHalf * 0.5f, cx, cy + kHalf * 0.5f, kThick, color);
        list.line(cx, cy + kHalf * 0.5f, cx + kHalf, cy - kHalf * 0.5f, kThick, color);
    }
    else if (chevron == Chevron::closed)
    {
        list.line(cx - kHalf * 0.5f, cy - kHalf, cx + kHalf * 0.5f, cy, kThick, color);
        list.line(cx + kHalf * 0.5f, cy, cx - kHalf * 0.5f, cy + kHalf, kThick, color);
    }
}

void draw_check(gfx::DrawList &list, float left, float cy)
{
    // Its shape is not mirrored in RTL (mirrored, it reads as a chevron).
    const bool flip = list.rtl_width() > 0.0f;
    const auto at = [&](float dx) { return flip ? left + 20.0f - dx : left + dx; };
    list.line(at(0.0f), cy + 1.0f, at(6.0f), cy + 7.0f, 3.0f, tone::accent);
    list.line(at(6.0f), cy + 7.0f, at(20.0f), cy - 7.0f, 3.0f, tone::accent);
}

void draw_row(gfx::DrawList &list, const ui::Fonts &fonts, const Rect &r, const RowLook &look,
              bool focused, float pop)
{
    constexpr float kPad = 20.0f;
    const float radius = metric::radius;
    if (focused)
        draw_focus(list, r, radius, FocusKind::stacked, pop);
    if (focused || !look.header)
        list.rounded_rect(r, radius, focused ? tone::s2 : tone::s1);
    float x = r.x + kPad;
    if (look.dot != nullptr)
    {
        list.circle(x + 7.0f, r.cy(), 7.0f, *look.dot);
        x += 14.0f + 14.0f;
    }
    float end = r.x + r.w - kPad;
    if (look.chevron != Chevron::none)
    {
        draw_chevron(list, end - 8.0f, r.cy(), look.chevron, focused ? tone::cream : tone::muted);
        end -= 16.0f + 14.0f;
    }
    if (look.chosen)
    {
        draw_check(list, end - 20.0f, r.cy());
        end -= 20.0f + 14.0f;
    }
    const ui::FontRef &face = look.header ? fonts.semibold : fonts.regular;
    const Color ink = focused || look.chosen || look.header ? tone::cream : tone::muted;
    ui::text(list, face, face.font->fit(look.label, look.text_size, end - x), x,
             baseline_for(r.cy(), look.text_size), look.text_size, ink);
}

} // namespace ptv::widgets
