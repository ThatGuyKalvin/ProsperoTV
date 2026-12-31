// ProsperoTV - A tile: a channel or a title, its picture in every state and its words.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"
#include "tv/widgets/art_view.hpp"
#include "tv/widgets/marquee.hpp"
#include "tv/widgets/ui_context.hpp"

#include <cstdint>
#include <string_view>

namespace ptv::widgets
{

// Filled by a presenter from Model and ArtService::state. Text comes as the faces can write it.
struct TileView
{
    std::string_view title, meta;
    ArtView art;
    Color dot[4] = {};
    unsigned dots = 0;     // source dots before the meta line, whose text names them
    float progress = -1.0f; // 0..1 watched; below 0: none
    bool favorite = false;
    const ui::FontRef *title_face = nullptr, *meta_face = nullptr; // null: semibold, regular
    std::string_view corner;   // a channel's picture size, at the line's end
    bool failed = false;       // a channel that would not open last time
    Color light = kClear;      // a channel's own light, its rods take it in focus
    const Marquee *marquee = nullptr; // the focused tile's: its long title scrolls
};

enum class TileShape : std::uint8_t
{
    channel, // a set's screen over the name and the line
    poster,  // the poster, the title under it in up to two lines
};

inline constexpr float kPosterTitleGap = 28.0f; // poster bottom to the title's first baseline

// focus 0..1. Only the parts that meet `visible` are drawn: text out of view is never shaped.
void draw_tile(gfx::DrawList &list, const UiContext &ui, const Rect &cell, TileShape shape,
               const TileView &view, float focus, const Rect &visible = {0, 0, kWidth, kHeight});
// The picture's place in a tile.
Rect tile_art(const Rect &cell, TileShape shape);
// The pair of rods of a set whose top edge is at base_y.
void draw_antenna(gfx::DrawList &list, float cx, float base_y, float height, Color color);

} // namespace ptv::widgets
