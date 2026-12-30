// ProsperoTV - Long text in a row: an ellipsis, a slow scroll in focus, or two lines.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace ptv::widgets
{

// The focused row's scroll: still for motion::marquee_delay, then motion::marquee_speed px/s
// to the end, a pause there, and back to the start; after kLoops it rests at the start until
// the focus moves. Reduce motion keeps it still (two lines instead).
class Marquee
{
  public:
    static constexpr int kLoops = 3;
    // The focused row, by its key: a new one starts the wait again.
    void focus(std::string_view key);
    void update(float dt, bool reduce_motion);
    // How far to move a text `overflow` px wider than its room.
    float offset(float overflow) const;
    bool still() const
    {
        return reduce_motion_;
    }

  private:
    std::string key_;
    float elapsed_ = 0.0f;
    bool reduce_motion_ = false;
};

// One row's text within `width`, its first baseline at `baseline`:
// - not focused (marquee null), or it fits: one line, cut with an ellipsis;
// - focused and too long: it scrolls inside its room (Marquee);
// - focused, too long, reduce motion: two lines, the second cut with an ellipsis (one line
//   with an ellipsis where `two_lines` is false: a place with no room under it).
// A cut edge of the scroll fades rather than slicing letters. The text's direction is read
// against the draw list's (mirrored or not). Returns the lines drawn.
int draw_long_text(gfx::DrawList &list, const ui::FontRef &face, std::string_view text, float x,
                   float baseline, float size, float width, Color color, const Marquee *marquee,
                   float line_height = 0.0f, bool two_lines = true);

// Lines joined back into one: a space between words, none between CJK lines.
std::string join_lines(const std::vector<std::string> &lines, std::size_t from);

// True when the text's first strong letter is Arabic or Hebrew.
bool starts_rtl(std::string_view text);

} // namespace ptv::widgets
