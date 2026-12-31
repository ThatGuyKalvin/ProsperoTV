// ProsperoTV - A block in the final shape of what is coming, with its shimmer.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/skeleton.hpp"
#include "tv/widgets/tokens.hpp"

#include "ui/components/progress.hpp"

#include <cmath>

namespace ptv::widgets
{

void draw_skeleton_block(gfx::DrawList &list, const Rect &r, float radius, float clock,
                         bool reduce_motion)
{
    if (reduce_motion)
    {
        list.rounded_rect(r, radius, tone::skeleton_block);
        return;
    }
    list.rounded_rect(r, radius, tone::skeleton_base);
    // Across and a third of a width either side, so it enters and leaves unseen.
    const float phase = std::fmod(clock / motion::shimmer, 1.0f);
    const float centre = r.x - r.w * 0.3f + phase * r.w * 1.6f;
    ui::draw_sweep(list, centre, r.w * 0.18f, r.x, r.x + r.w, r.y, r.h, tone::skeleton_shine);
}

void draw_tile_skeleton(gfx::DrawList &list, const Rect &cell, float clock, bool reduce_motion)
{
    constexpr float kRadius = 20.0f;
    list.rounded_rect(cell, kRadius, tone::skeleton_base);
    list.bordered_rect(cell, kRadius, kClear, metric::border, tone::disabled_line);
    draw_skeleton_block(list, {cell.x + 10.0f, cell.y + 10.0f, cell.w - 20.0f, 104.0f}, 16.0f,
                        clock, reduce_motion);
    const float room = cell.w - 40.0f;
    list.rounded_rect({cell.x + 20.0f, cell.y + 132.0f, room * 0.72f, 20.0f}, 8.0f,
                      tone::skeleton_block);
    list.rounded_rect({cell.x + 20.0f, cell.y + 166.0f, room * 0.42f, 14.0f}, 6.0f,
                      tone::skeleton_block);
}

} // namespace ptv::widgets
