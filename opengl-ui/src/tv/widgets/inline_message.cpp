// ProsperoTV - An inline message.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/inline_message.hpp"

#include "tv/widgets/tokens.hpp"

namespace ptv::widgets
{
namespace
{
constexpr float kDot = 6.0f;
constexpr float kGap = 14.0f;
} // namespace

void draw_inline(gfx::DrawList &list, const ui::Fonts &fonts, float x, float cy, float width,
                 const InlineMessage &message)
{
    if (message.text.empty())
        return;
    if (message.problem)
    {
        list.circle(x + kDot, cy, kDot, tone::bad);
        x += 2.0f * kDot + kGap;
        width -= 2.0f * kDot + kGap;
    }
    ui::text(list, fonts.regular, fonts.regular.font->fit(message.text, kInlineText, width), x,
             baseline_for(cy, kInlineText), kInlineText, tone::muted);
}

} // namespace ptv::widgets
