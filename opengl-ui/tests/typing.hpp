// ProsperoTV - The keyboard an App gives its Model, for tests without an App.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/model.hpp"
#include "tv/text_input.hpp"

namespace test
{

// One App frame: the keyboard's answer, the Model, then what the Model asks.
inline void typing_frame(ptv::TextInput &keys, ptv::Model &model)
{
    keys.poll();
    model.poll();
    keys.open_wanted();
}

} // namespace test
