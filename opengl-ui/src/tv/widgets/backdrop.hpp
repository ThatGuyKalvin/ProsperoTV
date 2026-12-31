// ProsperoTV - The picture behind a details page.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/art_pixels.hpp"
#include "tv/kit.hpp"

namespace ptv::widgets
{

struct BackdropView
{
    ImageTexture texture; // 0: nothing is drawn
    float opacity = 1.0f; // a new arrival's fade-in, the scrim's with it
};

// Where it goes on a `page`: metric::backdrop_w x backdrop_h at its top end corner, in the
// layout's direction (a mirrored draw list puts it at the other side).
Rect backdrop_rect(const Rect &page);

// The picture, graded (tone::backdrop_grade), and its scrim towards the start side and the
// bottom in `scrim`: the page's own opaque colour, so the picture melts into the page and the
// text over it keeps its contrast. `radius`: the page's corners.
void draw_backdrop(gfx::DrawList &list, const Rect &page, Color scrim, const BackdropView &view,
                   float radius = 0.0f);

} // namespace ptv::widgets
