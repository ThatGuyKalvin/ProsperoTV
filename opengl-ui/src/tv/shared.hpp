// ProsperoTV - What every screen shares: the logic, the theme, settings, messages.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"
#include "tv/model.hpp"
#include "tv/settings.hpp"
#include "tv/theme.hpp"
#include "tv/art_service.hpp"
#include "tv/messages.hpp"
#include "tv/preview.hpp"
#include "tv/ui_session.hpp"
#include "tv/widgets/focus.hpp"
#include "tv/widgets/hints.hpp"
#include "tv/widgets/ui_context.hpp"

namespace ptv
{

// For screens only; components take the UiContext.
struct Shared : UiContext
{
    Shared(Model &the_model, UiSession &the_session, const ui::Fonts &the_fonts,
           const Settings &the_settings)
        : UiContext(the_fonts, dusk()), model(the_model), session(the_session), art(the_session.art),
          messages(the_session.messages)
    {
        set_settings(the_settings);
    }

    // Keeps the context's flags in step with the settings.
    void set_settings(const Settings &next)
    {
        settings = next;
        reduce_motion = next.reduced_motion;
        larger_text = next.larger_text;
    }

    Model &model;
    UiSession &session;
    ArtService &art; // session.art
    Settings settings;
    // False while the tab bar, search or a layer has the focus: the screen shows no ring.
    bool screen_focused = true;
    // False while a layer drawn above the library and guide sheets has the focus.
    bool sheet_focused = true;
    // The app-drawn rings fade in as the focus arrives (widgets/focus.hpp).
    FocusPop focus_pop;
    // The one way a screen says something: a toast, a dialog, a field's message.
    Messages messages;
    LivePreview preview;
};

} // namespace ptv
