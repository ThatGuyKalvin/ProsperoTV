// ProsperoTV - Shared DASH clock and resource helpers.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "iptv_dash.h"
#include <charconv>
#include <limits>

namespace iptv::dash
{
using Wide = __int128_t;
constexpr auto maximum = std::numeric_limits<Time>::max();
constexpr std::size_t max_rows = 65536;

template <typename T> bool Integer(std::string_view value, T &out)
{
    if (value.empty())
        return false;
    T number{};
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), number);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size())
        return false;
    out = number;
    return true;
}

std::string Resolve(std::string_view base, std::string_view path);
std::string Expand(std::string_view text, const Track &track, const Segment *segment,
                   bool *uses_subnumber = nullptr);
} // namespace iptv::dash
