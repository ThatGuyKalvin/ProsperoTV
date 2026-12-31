// ProsperoTV - A decoded picture: straight RGBA, row by row.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <vector>

namespace ptv
{
// A picture on the GPU; id 0: none.
struct ImageTexture
{
    std::uint32_t id = 0;
    int width = 0, height = 0;
};
struct ImagePixels
{
    int width = 0, height = 0;
    std::vector<std::uint8_t> rgba;
};
} // namespace ptv
