// ProsperoTV - One item of a sheet.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/menu_item.hpp"

#include "tv/widgets/focus.hpp"
#include "tv/widgets/row.hpp"
#include "tv/widgets/tokens.hpp"

#include <algorithm>

namespace ptv::widgets
{
namespace
{
constexpr float kPad = 22.0f;
constexpr float kDot = 7.0f;
constexpr float kIcon = 10.0f; // the problem icon's radius
} // namespace

float item_height(const MenuItem &item)
{
    if (item.header)
        return kHeaderHeight;
    return item.detail.empty() && item.problem.empty() ? kItemHeight : kItemHeightTwo;
}

void draw_item(gfx::DrawList &list, const ui::Fonts &fonts, const Rect &r, const MenuItem &item,
               bool focused, float pop)
{
    if (item.header)
    {
        ui::text(list, fonts.semibold,
                 fonts.semibold.font->fit(item.label, metric::secondary, r.w - 2.0f * kPad),
                 r.x + kPad, r.y + r.h - 16.0f, metric::secondary, tone::muted);
        return;
    }
    const float radius = metric::radius;
    if (focused)
        draw_focus(list, r, radius, FocusKind::stacked, pop);
    list.rounded_rect(r, radius, focused ? tone::s2 : tone::s1);
    float x = r.x + kPad;
    float end = r.x + r.w - kPad;
    const bool two = !item.detail.empty() || !item.problem.empty();
    const float top = two ? r.y + 32.0f : r.cy();
    if (item.dot)
    {
        list.circle(x + kDot, top, kDot, *item.dot);
        x += 2.0f * kDot + 14.0f;
    }
    if (item.more)
    {
        draw_chevron(list, end - 8.0f, r.cy(), Chevron::closed,
                     focused ? tone::cream : tone::muted);
        end -= 16.0f + 14.0f;
    }
    if (item.checked)
    {
        draw_check(list, end - 20.0f, r.cy());
        end -= 20.0f + 14.0f;
    }
    if (!item.value.empty())
    {
        // The value has what a short label leaves, and 40 % of the row however long it is.
        const ui::FontRef &face = item.label_face ? *item.label_face : fonts.regular;
        const float share = (end - x) * 0.4f;
        const float room =
            two ? share : std::max(share, end - x - face.measure(item.label, metric::body) - 18.0f);
        const std::string value = fonts.regular.font->fit(item.value, metric::secondary, room);
        const float w = fonts.regular.measure(value, metric::secondary);
        ui::text(list, fonts.regular, value, end, baseline_for(r.cy(), metric::secondary),
                 metric::secondary, item.disabled ? tone::disabled_text : tone::muted,
                 gfx::Align::right);
        end -= w + 18.0f;
    }
    const Color ink = item.disabled ? tone::disabled_text : tone::cream;
    const ui::FontRef &label_face = item.label_face ? *item.label_face : fonts.regular;
    ui::text(list, label_face, label_face.font->fit(item.label, metric::body, end - x), x,
             baseline_for(top, metric::body), metric::body, ink);
    if (!two)
        return;
    const float second = r.y + r.h - 28.0f;
    float line_x = x;
    const float room = end - x;
    if (!item.detail.empty())
    {
        const float share = item.problem.empty() ? room : room * 0.55f;
        const ui::FontRef &face = item.detail_face ? *item.detail_face : fonts.regular;
        const std::string detail = face.font->fit(item.detail, metric::secondary, share);
        ui::text(list, face, detail, line_x, baseline_for(second, metric::secondary),
                 metric::secondary, item.disabled ? tone::disabled_text : tone::muted);
        line_x += face.measure(detail, metric::secondary) + 16.0f;
    }
    if (!item.problem.empty())
    {
        // The icon is a shape: the colour is never the only sign.
        const float cx = line_x + kIcon;
        list.circle(cx, second, kIcon, tone::bad);
        list.rounded_rect({cx - 1.5f, second - 6.0f, 3.0f, 7.5f}, 1.5f, tone::ink);
        list.circle(cx, second + 4.5f, 1.7f, tone::ink);
        const float text_x = line_x + 2.0f * kIcon + 10.0f;
        ui::text(list, fonts.regular,
                 fonts.regular.font->fit(item.problem, metric::secondary,
                                         std::max(0.0f, x + room - text_x)),
                 text_x, baseline_for(second, metric::secondary), metric::secondary, tone::bad);
    }
}

} // namespace ptv::widgets
