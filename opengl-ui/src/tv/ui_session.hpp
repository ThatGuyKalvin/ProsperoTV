// ProsperoTV - The interface state that outlives each App: kept across playback.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/art_service.hpp"
#include "tv/focus_memory.hpp"
#include "tv/messages.hpp"

namespace ptv
{

// Made once beside the Model and given to every App by reference. It never
// points into an App.
class UiSession
{
  public:
    UiSession() = default;
    UiSession(const UiSession &) = delete;
    UiSession &operator=(const UiSession &) = delete;

    // An App calls these from its constructor and destructor; one at a time.
    // A second App is logged once (and asserted in debug builds).
    void attach();
    void detach();
    bool attached() const
    {
        return attached_;
    }
    // Apps attached so far: the menu sessions this one has seen.
    unsigned menus() const
    {
        return menus_;
    }
    // A new Model (main, after a restore): nothing here may name the old one's items.
    void reset();

    FocusMemory focus;
    // Each App resumes it and suspends it as it goes (App::~App).
    ArtService art;
    // Acknowledgements, corner timers, the toast and dialogs not yet answered.
    MessageState messages;

  private:
    bool attached_ = false;
    bool warned_ = false;
    unsigned menus_ = 0;
};

} // namespace ptv
