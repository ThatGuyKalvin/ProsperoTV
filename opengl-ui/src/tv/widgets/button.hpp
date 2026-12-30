// ProsperoTV - Buttons that disable themselves, and where the focus goes when they do.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"

#include <string>
#include <vector>

namespace ptv::widgets
{

// The disable rule lives here and nowhere else:
// - disabled by its own press (Refresh while it runs, Move up at the top), in the same input
//   event: it keeps the focus, inert, until the next arrow, so a second Cross does nothing;
// - disabled by anything else: the focus goes on to the next enabled button in reading order
//   (the previous one at the end) in the same frame;
// - a control that stops a frame or more later, when a job ends, is `busy` instead: a
//   spinner in place, focusable and inert.
struct Button
{
    std::string label;
    bool enabled = true;
    bool busy = false;
};

// Buttons in reading order with one focus.
class ButtonGroup
{
  public:
    std::vector<Button> buttons;

    int focus() const
    {
        return focus_;
    }
    // On open: the first enabled button at or after index.
    void set_focus(int index);
    // True while the focused button is inert after disabling itself.
    bool holding() const
    {
        return holding_;
    }
    // An arrow: +1 next, -1 previous, skipping disabled buttons. False at the edge.
    bool move(int step);
    // A Cross: the index of the button to run, or -1 when the focus is on nothing that acts.
    int press();
    // After the screen has updated `enabled` and `busy`, in the same input event as a press and
    // once a frame: holds or hands on the focus as the rule says.
    void settle();

  private:
    bool takes_focus(int index) const;
    int focus_ = 0;
    int pressed_ = -1; // pressed in this input event
    bool holding_ = false;
};

// The busy spinner, where a button's label or icon would be.
void draw_busy(gfx::DrawList &list, float cx, float cy, float radius, Color color, float clock,
               bool reduce_motion);

} // namespace ptv::widgets
