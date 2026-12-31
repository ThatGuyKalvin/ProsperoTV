// ProsperoTV - The load timer.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/load_timer.hpp"

namespace ptv::widgets
{

LoadStage LoadTimer::stage(std::optional<std::uint64_t> started_ms, std::uint64_t now_ms)
{
    if (!started_ms || now_ms < *started_ms + kShowMs)
        return LoadStage::none;
    return now_ms < *started_ms + kBarMs ? LoadStage::waiting : LoadStage::long_wait;
}

} // namespace ptv::widgets
