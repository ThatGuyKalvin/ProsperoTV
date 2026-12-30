// ProsperoTV - A toast: a cream pill at the bottom centre that confirms the viewer's own action.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"

#include <string>

namespace ptv::widgets
{

struct ToastView
{
    std::string text;   // no full stop
    std::string object; // what it was done to (a channel's name), or empty
    float age = 0.0f;   // seconds on screen
    float left = 0.0f;  // seconds until it goes
};

inline constexpr float kToastText = 28.0f;
inline constexpr float kToastHeight = 64.0f;
inline constexpr float kToastMaxWidth = 1400.0f;
inline constexpr float kToastCentreY = 952.0f; // above the hint bar

// Its words on one line: the text, then the object, cut with … to the pill's width.
std::string toast_line(const ui::Fonts &fonts, const ToastView &view);
Rect toast_rect(const ui::Fonts &fonts, const ToastView &view);
// No button and no focus; it fades in and out (at once under reduce motion).
void draw_toast(gfx::DrawList &list, const ui::Fonts &fonts, const ToastView &view,
                bool reduce_motion);

} // namespace ptv::widgets
