// ProsperoTV - One line on the thing it is about: "Home server's movies aren't in yet".
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"

#include <string>

namespace ptv::widgets
{

struct InlineMessage
{
    std::string text; // a few words, no full stop
    bool problem = false; // a dot in `bad` before it; the words carry the meaning
};

inline constexpr float kInlineText = 24.0f;

// From `x` on the line centred on `cy`, cut with … to `width`; never focusable.
void draw_inline(gfx::DrawList &list, const ui::Fonts &fonts, float x, float cy, float width,
                 const InlineMessage &message);

} // namespace ptv::widgets
