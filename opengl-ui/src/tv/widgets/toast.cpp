// ProsperoTV - A toast.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/toast.hpp"

#include "tv/widgets/tokens.hpp"

#include <algorithm>

namespace ptv::widgets
{
namespace
{
constexpr float kPad = 36.0f;
} // namespace

std::string toast_line(const ui::Fonts &fonts, const ToastView &view)
{
    std::string line = view.text;
    if (!view.object.empty())
        line += " \xc2\xb7 " + view.object;
    return fonts.semibold.font->fit(line, kToastText, kToastMaxWidth - 2.0f * kPad);
}

Rect toast_rect(const ui::Fonts &fonts, const ToastView &view)
{
    const float width =
        fonts.semibold.font->measure(toast_line(fonts, view), kToastText) + 2.0f * kPad;
    return {(kWidth - width) * 0.5f, kToastCentreY - kToastHeight * 0.5f, width, kToastHeight};
}

void draw_toast(gfx::DrawList &list, const ui::Fonts &fonts, const ToastView &view,
                bool reduce_motion)
{
    if (view.text.empty() || view.left <= 0.0f)
        return;
    const float fade =
        reduce_motion ? 1.0f
                      : std::clamp(std::min(view.age, view.left) / motion::fade, 0.0f, 1.0f);
    const Rect r = toast_rect(fonts, view);
    list.push_opacity(fade);
    list.rounded_rect(r, r.h * 0.5f, tone::cream);
    ui::text(list, fonts.semibold, toast_line(fonts, view), r.cx(),
             baseline_for(r.cy(), kToastText), kToastText, tone::ink, gfx::Align::center);
    list.pop_opacity();
}

} // namespace ptv::widgets
