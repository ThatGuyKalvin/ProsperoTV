// ProsperoTV - An empty state.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/empty_state.hpp"

#include "tv/widgets/progress.hpp"
#include "tv/widgets/tokens.hpp"

namespace ptv::widgets
{
namespace
{
constexpr float kTitle = 40.0f;
} // namespace

void draw_empty(gfx::DrawList &list, const ui::Fonts &fonts, float cx, float top, float width,
                const EmptyView &view, bool focused, float pop)
{
    float y = top;
    ui::text(list, fonts.semibold, fonts.semibold.font->fit(view.title, kTitle, width), cx,
             baseline_for(y + kTitle * 0.6f, kTitle), kTitle, tone::cream, gfx::Align::center);
    y += kTitle + 28;
    if (!view.hint.empty())
    {
        ui::text(list, fonts.regular, fonts.regular.font->fit(view.hint, metric::body, width), cx,
                 baseline_for(y + 16, metric::body), metric::body, tone::muted,
                 gfx::Align::center);
        y += 56;
    }
    if (view.action != EmptyAction::none && !view.button.empty())
        draw_pill_button(list, fonts, cx, y + 12, view.button, focused, pop);
}

} // namespace ptv::widgets
