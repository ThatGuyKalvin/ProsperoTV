// ProsperoTV - The five empty states, in place of the list they stand for.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"

#include <cstdint>
#include <string>

namespace ptv::widgets
{

// These and only these (docs/UX_GUIDELINES.md, States glossary).
enum class EmptyKind : std::uint8_t
{
    no_source, // Add source
    all_off,   // Go to Sources
    no_list,   // Couldn't get ...: Try again; or the source has none: no button
    no_results, // a suggestion, no button
    filtered,  // Clear filters; or no favorites yet: a hint instead
};

enum class EmptyAction : std::uint8_t
{
    none,
    add_source,
    go_to_sources,
    try_again,
    clear_filters,
};

struct EmptyView
{
    EmptyKind kind = EmptyKind::no_list;
    std::string title;
    std::string hint; // a suggestion under the title
    EmptyAction action = EmptyAction::none;
    std::string button; // the action's verb
};

// Centred on cx from `top`. The button, when there is one, is the area's one focus.
void draw_empty(gfx::DrawList &list, const ui::Fonts &fonts, float cx, float top, float width,
                const EmptyView &view, bool focused, float pop = 1.0f);

} // namespace ptv::widgets
