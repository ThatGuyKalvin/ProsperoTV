// ProsperoTV - The interface state that outlives each App: kept across playback.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

namespace ptv
{

// Made once beside the Model and given to every App by reference. It never
// points into an App; focus memory, messages and art move in later.
class UiSession
{
  public:
    UiSession() = default;
    UiSession(const UiSession &) = delete;
    UiSession &operator=(const UiSession &) = delete;

    // An App calls these from its constructor and destructor; one at a time.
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

  private:
    bool attached_ = false;
    unsigned menus_ = 0;
};

} // namespace ptv
