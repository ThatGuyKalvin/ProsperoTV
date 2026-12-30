// ProsperoTV - The one focus ring.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/focus.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace ptv
{

float focus_reach(FocusKind kind)
{
    return kind == FocusKind::stacked ? metric::focus_width
                                      : metric::focus_gap + metric::focus_width;
}

Rect lifted(const Rect &r, float amount)
{
    const float scale = 1.0f + (metric::lift - 1.0f) * tween::clamp01(amount);
    return {r.cx() - r.w * scale * 0.5f, r.cy() - r.h * scale * 0.5f, r.w * scale, r.h * scale};
}

namespace
{

// The kit's glow is a filled shape; under a glass card it would tint the card. Drawn in bands
// clipped to the outside of r, it is light around the item only.
void outer_glow(gfx::DrawList &list, const Rect &r, float radius, const tone::Glow &glow,
                float amount)
{
    const float e = glow.blur * 2.0f;
    const Rect bands[] = {
        {r.x - e, r.y - e, r.w + 2.0f * e, e},
        {r.x - e, r.y + r.h, r.w + 2.0f * e, e},
        {r.x - e, r.y, e, r.h},
        {r.x + r.w, r.y, e, r.h},
    };
    const Color color = glow.color.with_alpha(glow.color.a * amount);
    for (const Rect &band : bands)
    {
        if (band.w <= 0.0f || band.h <= 0.0f)
            continue;
        list.push_clip(band);
        list.glow(r, radius, glow.blur, color);
        list.pop_clip();
    }
}

} // namespace

void draw_focus(gfx::DrawList &list, const Rect &r, float radius, FocusKind kind, float amount)
{
    amount = tween::clamp01(amount);
    if (amount <= 0.01f)
        return;
    if (kind == FocusKind::large)
        for (auto glow = tone::glow_large.rbegin(); glow != tone::glow_large.rend(); ++glow)
            outer_glow(list, r, radius, *glow, amount);
    else if (kind == FocusKind::small)
        outer_glow(list, r, radius, tone::glow_small, amount);
    const float reach = focus_reach(kind);
    list.bordered_rect(r.inset(-reach), radius > 0.0f ? radius + reach : 0.0f, kClear,
                       metric::focus_width, tone::cream.with_alpha(amount));
}

bool is_focus_ring(const gfx::Instance &item)
{
    const auto near = [](float a, float b) { return std::abs(a - b) < 0.02f; };
    // Icons drawn as strokes (a lens, a ring glyph) are smaller than any ring around an item.
    constexpr float kSmallest = 24.0f;
    return static_cast<gfx::Shape>(static_cast<unsigned>(item.params[3])) ==
               gfx::Shape::rounded_rect &&
           item.rect[2] >= kSmallest && item.rect[3] >= kSmallest && item.color_top[3] == 0.0f &&
           item.color_bottom[3] == 0.0f && item.params[1] >= metric::focus_width * 0.9f &&
           item.params[1] <= metric::focus_width * 1.25f &&
           near(item.border_color[0], tone::cream.r) && near(item.border_color[1], tone::cream.g) &&
           near(item.border_color[2], tone::cream.b) &&
           item.border_color[3] >= 0.2f; // a dimmed ring still reads as a ring
}

unsigned count_focus_rings(const gfx::DrawList &list)
{
    // The kit's ring carries a halo of wider strokes about the same centre: one ring.
    std::vector<const gfx::Instance *> rings;
    for (const auto &run : list.runs())
        if (!run.mesh)
            for (unsigned i = run.first; i < run.first + run.count; ++i)
            {
                const auto &item = list.instances()[i];
                if (!is_focus_ring(item))
                    continue;
                const auto same = [&](const gfx::Instance *seen)
                {
                    const auto near = [](float a, float b, float by)
                    { return std::abs(a - b) <= by; };
                    return near(seen->rect[0] + seen->rect[2] * 0.5f,
                                item.rect[0] + item.rect[2] * 0.5f, 4.0f) &&
                           near(seen->rect[1] + seen->rect[3] * 0.5f,
                                item.rect[1] + item.rect[3] * 0.5f, 4.0f) &&
                           near(seen->rect[2], item.rect[2], 16.0f) &&
                           near(seen->rect[3], item.rect[3], 16.0f);
                };
                if (std::none_of(rings.begin(), rings.end(), same))
                    rings.push_back(&item);
            }
    return static_cast<unsigned>(rings.size());
}

} // namespace ptv
