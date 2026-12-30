// ProsperoTV - What the shaper has done, for the tests.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>

namespace ptv::shaping
{

// Texts shaped so far: cache misses only, so a frame that draws only what it drew before adds
// nothing. Tests compare it before and after drawing a list.
std::uint64_t texts_shaped();

} // namespace ptv::shaping
