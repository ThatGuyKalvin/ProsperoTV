// ProsperoTV - The one focus ring: a cream outline with the ember light, and its pop.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"
#include "tv/widgets/motion.hpp"
#include "tv/widgets/tokens.hpp"

#include <cstdint>

namespace ptv
{

enum class FocusKind : std::uint8_t
{
    large,   // tiles, cards, posters: lifted, with the large glow
    small,   // buttons, chips, keys: the small glow
    stacked, // rows in a column: the ring hugs the row, no gap and no glow
};

// Call before the item draws its own fill: the light is filled and goes under it.
// The kit's components draw the same outline from the theme (focus_width, focus_gap).
void draw_focus(gfx::DrawList &list, const Rect &r, float radius, FocusKind kind,
                float amount = 1.0f);
// r grown about its centre by metric::lift at `amount` of focus.
Rect lifted(const Rect &r, float amount);
// A kit component's highlight: the ring while it holds focus, else none (the kit would keep
// a dim ring, a second one beside the ring that has focus).
inline ui::HighlightKind kit_highlight(bool active)
{
    return active ? ui::HighlightKind::ring : ui::HighlightKind::none;
}
// How far a ring reaches past its item: the room a container keeps so it is never clipped.
float focus_reach(FocusKind kind);

// A focus outline, dimmed or not, drawn by draw_focus or by the kit: for the one-ring tests.
bool is_focus_ring(const gfx::Instance &instance);
unsigned count_focus_rings(const gfx::DrawList &list);

// The pop as focus arrives: motion::focus long, cut by any press, none under reduce motion.
class FocusPop
{
  public:
    void arrive()
    {
        tween_.start(motion::focus);
    }
    void cut()
    {
        tween_.cut();
    }
    void update(float dt, bool reduce_motion)
    {
        tween_.update(dt, reduce_motion);
    }
    bool running() const
    {
        return tween_.running();
    }
    // 0 as it arrives, 1 at rest: the lift to draw with.
    float value() const
    {
        return tween_.value();
    }

  private:
    motion::Tween tween_;
};

} // namespace ptv
