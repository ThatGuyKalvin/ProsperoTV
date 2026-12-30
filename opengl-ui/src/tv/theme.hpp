// ProsperoTV - Dusk: the app's design language as kit tokens.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"
#include "tv/settings.hpp"
#include "tv/widgets/tokens.hpp"

namespace ptv
{

// Adapt the app-owned frame without changing channel images or video textures.
void apply_appearance(Frame &frame, const Settings &settings);
// Change font metrics before loading; measurement, fitting and drawing then agree.
bool load_menu_font(std::string data, gfx::Font &font, bool larger);

// A red sky after sunset, as the kit's frosted-glass recipe.
ui::Theme dusk();

// The sky behind everything. `lean` and `lean_dark` are the colours of the
// channel in focus and `amount` (0..1) how far the clouds take them.
gfx::BackdropSpec dusk_sky(Color lean, Color lean_dark, float amount, float time);

} // namespace ptv
