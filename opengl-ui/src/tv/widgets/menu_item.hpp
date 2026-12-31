// ProsperoTV - One item of a sheet: a label, a second line, a dot, a value, a problem.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"

#include <optional>
#include <string>

namespace ptv::widgets
{

struct MenuItem
{
    std::string label;
    std::string detail;        // a second line: the item is 96 px tall
    std::string value;         // at the end, muted
    std::optional<Color> dot;  // a source's dot; its name is in the label or the detail
    std::string problem;       // after the detail, in `bad` with an icon
    bool header = false;       // a section header: navigation skips it
    bool disabled = false;     // shown dimmed, never focused
    bool stay = false;         // Cross runs it and the sheet stays open
    bool checked = false;      // ✓ at the end: the one in use
    bool more = false;         // a chevron: it opens a level of its own
    int id = 0;                // the owner's
    // Provider text (a channel, a title) in the face that writes it; null: the regular face.
    const ui::FontRef *label_face = nullptr;
    const ui::FontRef *detail_face = nullptr;
};

inline constexpr float kItemHeight = 76.0f;
inline constexpr float kItemHeightTwo = 96.0f;
inline constexpr float kHeaderHeight = 56.0f;

float item_height(const MenuItem &item);
inline bool focusable(const MenuItem &item)
{
    return !item.header && !item.disabled;
}
// Draws the item in r (its height is item_height); `pop` is the ring's arrival while focused.
void draw_item(gfx::DrawList &list, const ui::Fonts &fonts, const Rect &r, const MenuItem &item,
               bool focused, float pop);

} // namespace ptv::widgets
