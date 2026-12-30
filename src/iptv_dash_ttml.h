// ProsperoTV - TTML documents and MP4 text samples.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "iptv_dash_player.h"

namespace iptv::dash
{
using TextBytes = std::span<const std::uint8_t>;

struct TtmlInput
{
    const Track &track;
    const Segment &ref;
    std::vector<TextCue> cues;
    std::size_t bytes_left = 2 * 1024 * 1024;
    std::size_t output_left = 4 * 1024 * 1024;
    std::size_t span_work_left = 8 * 1024 * 1024;
    bool document(TextBytes xml, Time start, Time end, std::span<const TextBytes> images = {});
};
} // namespace iptv::dash
