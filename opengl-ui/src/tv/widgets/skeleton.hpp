// ProsperoTV - A block in the final shape of what is coming, with its shimmer.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"

namespace ptv::widgets
{

// The block, and a band of light across it every motion::shimmer seconds; under reduce motion
// a still block. Every block on screen shares the clock, so the band crosses them together.
void draw_skeleton_block(gfx::DrawList &list, const Rect &r, float radius, float clock,
                         bool reduce_motion);
// A channel tile's shape: its picture, its name and its line.
void draw_tile_skeleton(gfx::DrawList &list, const Rect &cell, float clock, bool reduce_motion);

} // namespace ptv::widgets
