// ProsperoTV - The picture behind a details page.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/backdrop.hpp"
#include "tv/widgets/tokens.hpp"

#include <algorithm>

namespace ptv::widgets
{

Rect backdrop_rect(const Rect &page)
{
    const float w = std::min(metric::backdrop_w, page.w);
    const float h = std::min(metric::backdrop_h, page.h);
    return {page.x + page.w - w, page.y, w, h};
}

void draw_backdrop(gfx::DrawList &list, const Rect &page, Color scrim, const BackdropView &view,
                   float radius)
{
    if (view.texture.id == 0 || view.texture.width <= 0 || view.texture.height <= 0)
        return;
    const Rect r = backdrop_rect(page);
    // The middle of the picture that covers the box.
    const float ratio =
        static_cast<float>(view.texture.width) / static_cast<float>(view.texture.height);
    const float want = r.w / r.h;
    const Rect uv = ratio > want ? Rect{(1.0f - want / ratio) * 0.5f, 0, want / ratio, 1}
                                 : Rect{0, (1.0f - ratio / want) * 0.5f, 1, ratio / want};
    list.push_clip(page);
    // The picture and its scrim fade in together: never a dark box before the picture.
    list.push_opacity(std::clamp(view.opacity, 0.0f, 1.0f));
    const float bri = tone::backdrop_bri;
    list.image(view.texture.id, r, uv, {bri, bri, bri, 1.0f}, radius);
    // The grade: warm light at the top, the page's dark below, with less of the picture's own
    // colour (tone::backdrop_sat).
    const float grade = 1.0f - tone::backdrop_sat;
    list.gradient_rect(r, radius, tone::backdrop_grade[0].with_alpha(grade),
                       tone::backdrop_grade[1].with_alpha(grade));
    // The scrim: the page's colour, solid at the start edge and clear past the middle; up from
    // the bottom; and a veil over the rest so text at the end side keeps its contrast.
    list.gradient_rect_h({r.x, r.y, r.w * 0.58f, r.h}, 0.0f, scrim, scrim.with_alpha(0.0f));
    list.gradient_rect({r.x, r.y + r.h * 0.5f, r.w, r.h * 0.5f}, radius, scrim.with_alpha(0.0f),
                       scrim);
    list.rounded_rect(r, radius, scrim.with_alpha(0.45f));
    list.pop_opacity();
    list.pop_clip();
}

} // namespace ptv::widgets
