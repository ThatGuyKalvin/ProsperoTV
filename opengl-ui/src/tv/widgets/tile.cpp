// ProsperoTV - A tile: a channel or a title, its picture in every state and its words.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/tile.hpp"
#include "tv/widgets/tokens.hpp"

#include <algorithm>
#include <cmath>

namespace ptv::widgets
{
namespace
{
constexpr float kRadius = 20.0f;
constexpr float kInset = 10.0f;
constexpr float kArtHeight = 104.0f;
constexpr float kPosterRadius = 12.0f;
constexpr float kTitleSize = metric::secondary;
constexpr float kTitleLine = 28.0f;

bool meets(const Rect &a, const Rect &b)
{
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

const ui::FontRef &face_or(const ui::FontRef *face, const ui::FontRef &usual)
{
    return face != nullptr && face->font != nullptr ? *face : usual;
}

void draw_favorite(gfx::DrawList &list, const Rect &art)
{
    const float sx = art.x + art.w - 24.0f, sy = art.y + 24.0f;
    list.circle(sx, sy, 16.0f, tone::night.with_alpha(0.55f));
    list.star(sx, sy - 1.0f, 10.0f, tone::accent);
}

// Dots, each named by the line after them; returns where the line's text starts.
float draw_dots(gfx::DrawList &list, const TileView &view, float x, float cy)
{
    for (unsigned i = 0; i < std::min(view.dots, 4u); ++i)
    {
        list.circle(x + 5.0f, cy, 5.0f, view.dot[i]);
        x += 14.0f;
    }
    return view.dots > 0 ? x + 4.0f : x;
}

void draw_channel(gfx::DrawList &list, const UiContext &ui, const Rect &cell,
                  const TileView &view, float focus, const Rect &visible)
{
    const ui::Fonts &fonts = ui.fonts;
    // At rest a veil over the page; in focus solid, so the light around it never washes the
    // text. The rods above take the channel's light.
    const Color metal = gfx::mix(kWhite.with_alpha(0.46f), gfx::mix(view.light, kWhite, 0.4f),
                                 view.light.a > 0.0f ? focus : 0.0f);
    draw_antenna(list, cell.cx(), cell.y + 1.0f, 18.0f, metal);
    list.rounded_rect(cell, kRadius,
                      gfx::mix(kWhite.with_alpha(0.06f), tone::panel_lit.with_alpha(0.97f), focus));
    list.bordered_rect(cell, kRadius, kClear, metric::border,
                       kWhite.with_alpha(0.12f + 0.14f * focus));
    const Rect art = tile_art(cell, TileShape::channel);
    list.rounded_rect(art.inset(-2.0f), 18.0f, tone::night.with_alpha(0.5f));
    draw_art(list, ui, art, 16.0f, view.art);
    if (view.favorite)
        draw_favorite(list, art);
    const Rect words{cell.x, art.y + art.h, cell.w, cell.y + cell.h - art.y - art.h};
    if (!meets(words, visible) || fonts.semibold.font == nullptr)
        return;
    const float x = cell.x + 20.0f, room = cell.w - 40.0f;
    draw_long_text(list, face_or(view.title_face, fonts.semibold), view.title, x,
                   cell.y + 150.0f, 23.0f, room, ui.theme.text, view.marquee, 0.0f, false);
    const float corner =
        view.corner.empty() ? 0.0f : fonts.mono.measure(view.corner, 17.0f) + 14.0f;
    float at = x;
    if (view.failed)
    {
        // It would not open last time: said before the player tries again.
        list.circle(at + 5.0f, cell.y + 173.0f, 5.0f, tone::bad);
        at += 18.0f;
    }
    at = draw_dots(list, view, at, cell.y + 173.0f);
    const ui::FontRef &meta = face_or(view.meta_face, fonts.regular);
    ui::text(list, meta, meta.font->fit(view.meta, 19.0f, room - corner - (at - x)), at,
             cell.y + 180.0f, 19.0f, ui.theme.text_muted);
    if (!view.corner.empty())
        ui::text(list, fonts.mono, view.corner, cell.x + cell.w - 20.0f, cell.y + 180.0f, 17.0f,
                 ui.theme.text_muted, gfx::Align::right);
}

void draw_poster(gfx::DrawList &list, const UiContext &ui, const Rect &cell, const TileView &view,
                 float focus, const Rect &visible)
{
    const Rect art = tile_art(cell, TileShape::poster);
    if (meets(art, visible))
    {
        draw_art(list, ui, art, kPosterRadius, view.art);
        if (view.favorite)
            draw_favorite(list, art);
        if (view.progress >= 0.0f)
        {
            const Rect bar{art.x + 10.0f, art.y + art.h - 14.0f, art.w - 20.0f, 4.0f};
            list.rounded_rect(bar, 2.0f, tone::black.with_alpha(0.5f));
            list.rounded_rect({bar.x, bar.y, bar.w * std::clamp(view.progress, 0.0f, 1.0f), bar.h},
                              2.0f, tone::accent);
        }
    }
    // The title under it: two lines, shaped only when it can be seen.
    const float first = art.y + art.h + kPosterTitleGap;
    const Rect words{cell.x, art.y + art.h, cell.w, kPosterTitleGap + 2.0f * kTitleLine};
    if (view.title.empty() || !meets(words, visible) || ui.fonts.semibold.font == nullptr)
        return;
    const ui::FontRef &face = face_or(view.title_face, ui.fonts.semibold);
    ui::paragraph(list, face, view.title, cell.x, first, kTitleSize, cell.w, kTitleLine,
                  focus > 0.5f ? ui.theme.text : ui.theme.text_muted, 2);
}
} // namespace

Rect tile_art(const Rect &cell, TileShape shape)
{
    if (shape == TileShape::poster)
        return {cell.x, cell.y, cell.w, std::round(cell.w * 1.5f)};
    return {cell.x + kInset, cell.y + kInset, cell.w - 2.0f * kInset, kArtHeight};
}

void draw_tile(gfx::DrawList &list, const UiContext &ui, const Rect &cell, TileShape shape,
               const TileView &view, float focus, const Rect &visible)
{
    if (!meets(cell.inset(-24.0f), visible)) // the rods and the ring reach past the cell
        return;
    if (shape == TileShape::channel)
        draw_channel(list, ui, cell, view, focus, visible);
    else
        draw_poster(list, ui, cell, view, focus, visible);
}

void draw_antenna(gfx::DrawList &list, float cx, float base_y, float height, Color color)
{
    const float thick = std::max(2.0f, height * 0.085f);
    const float tip = thick * 1.15f;
    // Two rods, the left one leaning further, as on a set that has been tuned by hand.
    const float left_x = cx - height * 0.95f;
    const float left_y = base_y - height * 0.86f;
    const float right_x = cx + height * 0.78f;
    const float right_y = base_y - height;
    list.line(cx - height * 0.1f, base_y, left_x, left_y, thick, color);
    list.line(cx + height * 0.1f, base_y, right_x, right_y, thick, color);
    list.circle(left_x, left_y, tip, color);
    list.circle(right_x, right_y, tip, color);
    // The mount they turn in.
    const float mount = height * 0.56f;
    list.rounded_rect({cx - mount * 0.5f, base_y - mount * 0.3f, mount, mount * 0.6f}, mount * 0.3f,
                      color);
}

} // namespace ptv::widgets
