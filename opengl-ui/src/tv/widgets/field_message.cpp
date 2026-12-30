// ProsperoTV - A form field and its message.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/field_message.hpp"

#include "tv/widgets/tokens.hpp"

#include <algorithm>
#include <string>
#include <vector>

namespace ptv::widgets
{
namespace
{
constexpr float kLabelGap = 12.0f;   // label to box
constexpr float kMessageGap = 12.0f; // box to message
constexpr float kMessageH = 44.0f;
constexpr float kIcon = 11.0f; // its radius
constexpr float kMessageLine = 30.0f; // each line past the first
} // namespace

Color problem_surface(ProblemSurface surface)
{
    return surface == ProblemSurface::s2 ? tone::s2 : tone::s1;
}

float field_height(const FieldView &field)
{
    return kFieldLabel + kLabelGap + kFieldBox + (field.message ? kMessageGap + kMessageH : 0.0f);
}

Rect field_box(float x, float top, float width)
{
    return {x, top + kFieldLabel + kLabelGap, width, kFieldBox};
}

float draw_problem(gfx::DrawList &list, const ui::Fonts &fonts, float x, float top, float width,
                   std::string_view text, ProblemSurface surface, int lines)
{
    const float left = x + 14.0f + 2.0f * kIcon + 12.0f;
    const float room = x + width - 14.0f - left;
    std::vector<std::string> said = lines > 1 ? fonts.regular.font->wrap(text, kFieldMessage, room)
                                              : std::vector<std::string>{std::string(text)};
    if (said.empty())
        said.emplace_back();
    if (said.size() > static_cast<std::size_t>(std::max(lines, 1)))
    {
        // The last line kept takes the rest, cut.
        std::string rest;
        for (std::size_t i = static_cast<std::size_t>(lines) - 1; i < said.size(); ++i)
            rest += (rest.empty() ? "" : " ") + said[i];
        said.resize(static_cast<std::size_t>(lines));
        said.back() = rest;
    }
    const float extra = static_cast<float>(said.size() - 1) * kMessageLine;
    const Rect line{x, top, width, kMessageH + extra};
    list.rounded_rect(line, metric::radius * 0.5f, problem_surface(surface));
    const float cy = top + kMessageH * 0.5f;
    const float icon = x + 14.0f + kIcon;
    // The icon is a shape, so colour is never the only sign.
    list.circle(icon, cy, kIcon, tone::field_error);
    list.rounded_rect({icon - 1.5f, cy - 6.5f, 3.0f, 8.0f}, 1.5f, tone::ink);
    list.circle(icon, cy + 5.0f, 1.8f, tone::ink);
    for (std::size_t i = 0; i < said.size(); ++i)
        ui::text(list, fonts.regular, fonts.regular.font->fit(said[i], kFieldMessage, room), left,
                 baseline_for(cy + static_cast<float>(i) * kMessageLine, kFieldMessage),
                 kFieldMessage, tone::cream);
    return line.h;
}

void draw_field(gfx::DrawList &list, const ui::Fonts &fonts, float x, float top, float width,
                const FieldView &field)
{
    ui::text(list, fonts.semibold, fonts.semibold.font->fit(field.label, kFieldLabel, width), x,
             top + kFieldLabel * 0.8f, kFieldLabel, tone::muted);
    const Rect box = field_box(x, top, width);
    list.rounded_rect(box, metric::radius * 0.5f, tone::s1);
    list.rounded_rect({box.x, box.y + box.h - metric::field_error_line, box.w,
                       metric::field_error_line},
                      0.0f, field.message ? tone::field_error : tone::line);
    ui::text(list, fonts.regular,
             fonts.regular.font->fit(field.value, kFieldText, box.w - 2.0f * 20.0f), box.x + 20.0f,
             baseline_for(box.cy(), kFieldText), kFieldText, tone::cream);
    if (field.message)
        draw_problem(list, fonts, x, box.y + box.h + kMessageGap, width, field.message->text,
                     ProblemSurface::s1);
}

} // namespace ptv::widgets
