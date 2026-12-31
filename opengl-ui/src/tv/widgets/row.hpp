// ProsperoTV - One row of a column: a source dot, a label and a chevron or check, in focus or not.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"

#include <cstdint>
#include <string_view>

namespace ptv::widgets
{

enum class Chevron : std::uint8_t
{
    none,
    open,   // ▾
    closed, // ▸, and ◂ in a mirrored list
};

struct RowLook
{
    std::string_view label;
    const Color *dot = nullptr; // a source's dot, its name always beside it
    Chevron chevron = Chevron::none;
    bool header = false; // semibold, no fill at rest
    bool chosen = false; // a check mark at the end
    float text_size = 28.0f;
};

// Draws one row in r; `pop` is the ring's arrival while focused.
void draw_row(gfx::DrawList &list, const ui::Fonts &fonts, const Rect &r, const RowLook &look,
              bool focused, float pop);
// The chevron alone, centred on (cx, cy): drawn with lines, so a mirrored list mirrors it.
void draw_chevron(gfx::DrawList &list, float cx, float cy, Chevron chevron, Color color);
// The check mark, 20 px wide from `left`, in accent; its shape is never mirrored.
void draw_check(gfx::DrawList &list, float left, float cy);

} // namespace ptv::widgets
