// ProsperoTV - The interface state that outlives each App.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/ui_session.hpp"

#include <cassert>

namespace ptv
{

void UiSession::attach()
{
    assert(!attached_);
    attached_ = true;
    ++menus_;
}

void UiSession::detach()
{
    assert(attached_);
    attached_ = false;
}

} // namespace ptv
