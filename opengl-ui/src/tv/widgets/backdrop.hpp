// ProsperoTV - The picture behind a page: a details page's, or Home's hero.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/art_pixels.hpp"
#include "tv/kit.hpp"

#include <cstdint>

namespace ptv::widgets
{

enum class BackdropKind : std::uint8_t
{
    details, // metric::backdrop_w x backdrop_h at the end side, under a scrim
    home,    // metric::hero_w x hero_h at the end side, at tone::hero_opacity
};

struct BackdropView
{
    ImageTexture texture; // 0: nothing is drawn
    float opacity = 1.0f; // a new arrival's fade-in
};

// Where it goes on a `page` (its top end corner, in the layout's direction; a mirrored draw
// list puts it at the other side).
Rect backdrop_rect(BackdropKind kind, const Rect &page);
// The picture, graded (tone::backdrop_grade), and its scrim towards the start side and the
// bottom in `scrim`: the page's own colour, so the text over it keeps its contrast.
// `radius`: the page's corners.
void draw_backdrop(gfx::DrawList &list, BackdropKind kind, const Rect &page, Color scrim,
                   const BackdropView &view, float radius = 0.0f);

} // namespace ptv::widgets
