// ProsperoTV - Buttons that disable themselves.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/button.hpp"

#include "tv/widgets/tokens.hpp"

namespace ptv::widgets
{

bool ButtonGroup::takes_focus(int index) const
{
    if (index < 0 || index >= static_cast<int>(buttons.size()))
        return false;
    const Button &button = buttons[static_cast<std::size_t>(index)];
    return button.enabled || button.busy;
}

void ButtonGroup::set_focus(int index)
{
    holding_ = false;
    pressed_ = -1;
    const int count = static_cast<int>(buttons.size());
    focus_ = index < 0 ? 0 : index >= count ? (count > 0 ? count - 1 : 0) : index;
    for (int i = focus_; i < count; ++i)
        if (takes_focus(i))
        {
            focus_ = i;
            return;
        }
    for (int i = focus_; i >= 0; --i)
        if (takes_focus(i))
        {
            focus_ = i;
            return;
        }
}

bool ButtonGroup::move(int step)
{
    holding_ = false;
    for (int i = focus_ + step; i >= 0 && i < static_cast<int>(buttons.size()); i += step)
        if (takes_focus(i))
        {
            focus_ = i;
            return true;
        }
    return false;
}

int ButtonGroup::press()
{
    if (holding_ || focus_ >= static_cast<int>(buttons.size()))
        return -1;
    const Button &button = buttons[static_cast<std::size_t>(focus_)];
    if (!button.enabled || button.busy)
        return -1;
    pressed_ = focus_;
    return focus_;
}

void ButtonGroup::settle()
{
    const int pressed = pressed_;
    pressed_ = -1;
    if (buttons.empty())
    {
        focus_ = 0;
        holding_ = false;
        return;
    }
    if (focus_ >= static_cast<int>(buttons.size()))
        focus_ = static_cast<int>(buttons.size()) - 1;
    if (takes_focus(focus_))
    {
        holding_ = false;
        return;
    }
    if (pressed == focus_ || holding_)
    {
        holding_ = true;
        return;
    }
    // Disabled from elsewhere: on in reading order, back from the end.
    for (int i = focus_ + 1; i < static_cast<int>(buttons.size()); ++i)
        if (takes_focus(i))
        {
            focus_ = i;
            return;
        }
    for (int i = focus_ - 1; i >= 0; --i)
        if (takes_focus(i))
        {
            focus_ = i;
            return;
        }
}

void draw_busy(gfx::DrawList &list, float cx, float cy, float radius, Color color, float clock,
               bool reduce_motion)
{
    const float thickness = radius * 0.3f;
    list.ring(cx, cy, radius, thickness, color.with_alpha(color.a * 0.2f));
    // Reduce motion: the arc stands still, still saying "working".
    list.arc(cx, cy, radius, thickness, reduce_motion ? 0.0f : clock * 4.6f, 2.2f, color);
}

} // namespace ptv::widgets
