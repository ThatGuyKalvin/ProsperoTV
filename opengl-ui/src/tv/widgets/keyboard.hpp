// ProsperoTV - The on-screen keyboard: a to z and 0 to 9 in Latin order, Space, Delete, Clear and
// More characters (the system keyboard).
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace ptv::widgets
{

class Keyboard
{
  public:
    static constexpr int kColumns = 6;
    static constexpr int kGridRows = 6; // a-z, 0-9
    static constexpr int kRows = kGridRows + 2;
    static constexpr float kKeyW = 88.0f;
    static constexpr float kKeyH = 72.0f;
    static constexpr float kGap = 10.0f;

    enum class Key : std::uint8_t
    {
        character,
        space,
        erase,
        clear,
        more, // More characters: the system keyboard
    };
    enum class Result : std::uint8_t
    {
        none,
        moved,
        refused,
        typed,  // the text changed
        edge,   // the start edge (toward the results): the owner takes the focus
        up,     // above the first row: the owner's field
        more,   // More characters
        closed, // Back
    };

    void open()
    {
        open_ = true;
    }
    void close()
    {
        open_ = false;
    }
    bool is_open() const
    {
        return open_;
    }

    // Cross presses the focused key; Triangle is Space, Square Delete. The app's arrows, already
    // turned round in RTL: the letter rows turn them back, so Right is
    // always the next letter; the Space row follows the mirrored layout. `text` is cut at
    // `limit` bytes, on a character's boundary.
    Result handle(const InputFrame &input, ui::Feedback &feedback, std::string &text,
                  std::size_t limit);
    // What a key does to `text`, pressed or by its shortcut (Triangle Space, Square Delete).
    Result act(Key key, ui::Feedback &feedback, std::string &text, std::size_t limit) const;
    // Typed from elsewhere (a phone, a physical keyboard): printable characters only.
    static bool type(std::string &text, std::string_view typed, std::size_t limit);

    static float width()
    {
        return kColumns * kKeyW + (kColumns - 1) * kGap;
    }
    static float height()
    {
        return kRows * kKeyH + (kRows - 1) * kGap;
    }

    int row() const
    {
        return row_;
    }
    int index() const
    {
        return index_;
    }
    Key key() const
    {
        return key_at(row_, index_);
    }
    // The focused character, or 0 on a word key.
    char character() const;
    void focus_character(char c);
    void focus_key(Key key);

    // Where a key is drawn on screen (the list's direction applied), for `area` in the layout.
    static Rect key_rect(int row, int index, const Rect &area, bool rtl);
    static int keys_in(int row)
    {
        return row < kGridRows ? kColumns : row == kGridRows ? 3 : 1;
    }
    static Key key_at(int row, int index);
    static char character_at(int row, int index);

    void draw(gfx::DrawList &list, const ui::Fonts &fonts, const Rect &area, bool focused,
              float pop) const;

  private:
    // Columns 0 to 5, left to right on screen.
    static int start(int row, int index, bool rtl);
    static int span(int row);
    static int index_at(int row, int column, bool rtl);

    bool open_ = false;
    int row_ = 0, index_ = 0;
    int anchor_ = 0; // the column vertical moves keep
};

} // namespace ptv::widgets
