// ProsperoTV - What a component may read while it draws: fonts, theme, flags, the clock.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"

namespace ptv
{

// No Model, no preview and no settings type: a component sees only this.
struct UiContext
{
    UiContext(const ui::Fonts &the_fonts, const ui::Theme &the_theme)
        : fonts(the_fonts), theme(the_theme)
    {
    }

    const ui::Fonts &fonts;
    ui::Theme theme;
    bool reduce_motion = false;
    bool larger_text = false;
    float clock = 0.0f; // free-running seconds, for idle motion
};

} // namespace ptv
