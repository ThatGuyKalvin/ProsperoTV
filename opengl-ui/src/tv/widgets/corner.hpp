// ProsperoTV - The status corner: one or two words at the top end, never focusable.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"

#include <string>

namespace ptv::widgets
{

struct CornerView
{
    std::string text; // never a source's name
    bool problem = false; // a dot in `bad`; otherwise the spinner (work)
};

inline constexpr float kCornerHeight = 52.0f;
inline constexpr float kCornerMaxWidth = 360.0f;
inline constexpr float kCornerText = 26.0f;
inline constexpr float kCornerTextSmall = 22.0f; // when the header is short of room

// The room the words have inside a corner at most `width` wide (360 px unless the header has less).
float corner_text_room(float width = kCornerMaxWidth);
// Where it rests, its end edge at `end` and centred on `cy`; words too long step down to
// kCornerTextSmall. Words that do not fit even then are not drawn at all.
Rect corner_rect(const ui::Fonts &fonts, const CornerView &view, float end, float cy,
                 float width = kCornerMaxWidth);
// Whether the words fit whole in a corner `width` wide, at one size or the other.
bool corner_fits(const ui::Fonts &fonts, const CornerView &view, float width);
void draw_corner(gfx::DrawList &list, const ui::Fonts &fonts, const CornerView &view, float end,
                 float cy, float clock, bool reduce_motion, float width = kCornerMaxWidth);

} // namespace ptv::widgets
