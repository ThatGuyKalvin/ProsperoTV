// ProsperoTV - What a wait shows by how long it has run: nothing, a skeleton or spinner, a bar.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <optional>

namespace ptv::widgets
{

enum class LoadStage : std::uint8_t
{
    none,    // no wait, or under 1 s
    waiting, // 1-10 s: a skeleton for lists and pages, a spinner on the element for an action
    long_wait, // over 10 s: a bar named by its object, and Cancel
};

// Keeps nothing: the start time is the Model's (its job's), so a new App reads the same wait.
struct LoadTimer
{
    static constexpr std::uint64_t kShowMs = 1000;
    static constexpr std::uint64_t kBarMs = 10000;
    static LoadStage stage(std::optional<std::uint64_t> started_ms, std::uint64_t now_ms);
};

} // namespace ptv::widgets
