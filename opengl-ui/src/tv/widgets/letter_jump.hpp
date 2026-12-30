// ProsperoTV - Letter jump: '#' and A to Z over the list, 9 keys a row; Cross jumps, Back closes.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/channel_text.hpp"
#include "tv/kit.hpp"

#include <array>

namespace ptv::widgets
{

class LetterJump
{
  public:
    static constexpr int kColumns = 9;
    static constexpr float kKey = 76.0f;
    static constexpr float kGap = 12.0f;

    // Opens on `current`, the letter the list is at (-1: none). `leads[letter]`: it has items
    // under it. Arrows stop at a row's ends.
    void open(int current, const std::array<bool, kLetterCount> &leads);
    void close()
    {
        open_ = false;
    }
    // Worth opening: two letters or more lead somewhere. Otherwise the edge refuses.
    static bool worth_opening(const std::array<bool, kLetterCount> &leads)
    {
        int count = 0;
        for (const bool leads_somewhere : leads)
            count += leads_somewhere ? 1 : 0;
        return count >= 2;
    }
    bool is_open() const
    {
        return open_;
    }
    int focus() const
    {
        return focus_;
    }
    int current() const
    {
        return current_;
    }
    // Arrows move between letters that lead somewhere, never round or onto the next row. Cross: the
    // letter to jump to, which closes it; otherwise -1. In RTL the keys keep their Latin order, as
    // the on-screen keyboard does.
    int handle(const InputFrame &input, ui::Feedback &feedback);
    // Back closes it, the list where it was. True when it was open.
    bool back();
    // The panel, centred on the screen.
    static Rect panel();
    Rect key_rect(int letter) const;
    // `note`, when given, sits under the title (such as the order the list took to open it).
    void draw(gfx::DrawList &list, const ui::Fonts &fonts, std::string_view title, float pop,
              std::string_view note = {}) const;

  private:
    int step_across(int step) const;
    int step_rows(int step) const;
    bool open_ = false;
    int focus_ = 0, current_ = 0;
    std::array<bool, kLetterCount> leads_{};
};

} // namespace ptv::widgets
