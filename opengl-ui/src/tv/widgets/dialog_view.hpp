// ProsperoTV - A blocking message as the kit's dialog: at most three verbs, focus on the safe one.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"
#include "ui/components/dialog.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace ptv::widgets
{

// What a verb does once chosen; the screen that shows the dialog acts on it.
enum class Verb : std::uint8_t
{
    back,   // closes, nothing else
    watch,  // plays the reminder's channel
    choose, // opens the scheduled programs
    unlock, // asks for the parent PIN
};

struct DialogVerb
{
    std::string label;
    Verb verb = Verb::back;
};

// The viewer's own action failed and they must know, or a decision.
struct DialogView
{
    std::string title;
    std::string body; // a sentence, with its full stop
    std::vector<DialogVerb> verbs; // one to three
    unsigned focus = 0;            // the safe or likely choice
    std::string channel;           // Verb::watch's
    std::int64_t source = 0;       // a programme's source: shown only while it is in use
    std::int64_t ends_unix = 0;    // a programme's end: gone past it
    std::int64_t job = 0;          // a recording's: two recordings are two dialogs
    bool unprompted = false;       // arrived by itself: the focus on Back, Cross held a moment
    std::uint32_t serial = 0;      // set as it is queued
};

// A failure with its title and its sentence, and Back.
DialogView problem(std::string title, std::string body);

inline constexpr std::size_t kMaxVerbs = 3;

// The kit's content: verbs past the third are dropped, the focus kept on one that exists.
ui::DialogContent dialog_content(const DialogView &view);
// Only the focused answer looks like the main one; call after each move.
void follow_focus(ui::Dialog &dialog);

} // namespace ptv::widgets
