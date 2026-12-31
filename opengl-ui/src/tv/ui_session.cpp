// ProsperoTV - The interface state that outlives each App.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/ui_session.hpp"

#include "tv/diag.hpp"

#include <cassert>

namespace ptv
{

void UiSession::attach()
{
    if (attached_ && !warned_)
    {
        warned_ = true;
        diag::log("ui session: a second App attached");
    }
    assert(!attached_);
    attached_ = true;
    ++menus_;
}

void UiSession::detach()
{
    assert(attached_);
    attached_ = false;
}

void UiSession::reset()
{
    focus.clear();
    art.clear();
    messages.reset();
}

} // namespace ptv
