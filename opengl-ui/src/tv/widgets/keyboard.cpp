// ProsperoTV - The on-screen keyboard.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/keyboard.hpp"

#include "tv/i18n.hpp"
#include "tv/widgets/focus.hpp"
#include "tv/widgets/tokens.hpp"

#include <algorithm>

namespace ptv::widgets
{
namespace
{
constexpr const char *kCharacters[Keyboard::kGridRows] = {"abcdef", "ghijkl", "mnopqr",
                                                          "stuvwx", "yz1234", "567890"};

Direction turned(Direction nav)
{
    return nav == Direction::left    ? Direction::right
           : nav == Direction::right ? Direction::left
                                     : nav;
}

// The length of the UTF-8 sequence that starts with `lead`.
std::size_t sequence(unsigned char lead)
{
    return lead < 0x80 ? 1 : lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : lead >= 0xc0 ? 2 : 1;
}
} // namespace

Keyboard::Key Keyboard::key_at(int row, int index)
{
    if (row < kGridRows)
        return Key::character;
    if (row == kGridRows)
        return index == 0 ? Key::space : index == 1 ? Key::erase : Key::clear;
    return Key::more;
}

char Keyboard::character_at(int row, int index)
{
    return row >= 0 && row < kGridRows && index >= 0 && index < kColumns ? kCharacters[row][index]
                                                                         : '\0';
}

char Keyboard::character() const
{
    return character_at(row_, index_);
}

void Keyboard::focus_character(char c)
{
    for (int row = 0; row < kGridRows; ++row)
        for (int index = 0; index < kColumns; ++index)
            if (kCharacters[row][index] == c)
            {
                row_ = row;
                index_ = anchor_ = index;
                return;
            }
}

void Keyboard::focus_key(Key key)
{
    for (int row = kGridRows; row < kRows; ++row)
        for (int index = 0; index < keys_in(row); ++index)
            if (key_at(row, index) == key)
            {
                row_ = row;
                index_ = index;
                anchor_ = start(row, index, interface_rtl());
                return;
            }
}

int Keyboard::span(int row)
{
    return row < kGridRows ? 1 : row == kGridRows ? 2 : kColumns;
}

int Keyboard::start(int row, int index, bool rtl)
{
    if (row < kGridRows)
        return index; // Latin order in every language
    if (row == kGridRows)
        return rtl ? kColumns - 2 - 2 * index : 2 * index; // this row mirrors
    return 0;
}

int Keyboard::index_at(int row, int column, bool rtl)
{
    if (row < kGridRows)
        return column;
    if (row == kGridRows)
        return rtl ? (kColumns - 1 - column) / 2 : column / 2;
    return 0;
}

Keyboard::Result Keyboard::handle(const InputFrame &input, ui::Feedback &feedback,
                                  std::string &text, std::size_t limit)
{
    if (!open_)
        return Result::none;
    if (input.is_pressed(Action::back))
    {
        open_ = false;
        feedback.play(audio::Cue::back);
        return Result::closed;
    }
    const bool rtl = interface_rtl();
    // Triangle is Space and Square Delete from any key, as on the system keyboard.
    if (input.is_pressed(Action::north))
        return act(Key::space, feedback, text, limit);
    if (input.is_pressed(Action::west))
        return act(Key::erase, feedback, text, limit);
    if (input.is_pressed(Action::confirm))
        return act(key(), feedback, text, limit);
    if (input.nav == Direction::none)
        return Result::none;
    // Back to the arrow as pressed: the keys are where they look.
    const Direction pressed = rtl ? turned(input.nav) : input.nav;
    const int from = start(row_, index_, rtl), wide = span(row_);
    const auto refuse = [&]
    {
        if (!input.nav_repeat)
            feedback.play(audio::Cue::error, 1.0f, 0.0f, 0.6f);
        return Result::refused;
    };
    switch (pressed)
    {
    case Direction::left:
    case Direction::right:
    {
        const int column = pressed == Direction::left ? from - 1 : from + wide;
        if (column < 0 || column >= kColumns)
        {
            // The start edge hands the focus on; the screen's own edge refuses.
            if (input.nav == Direction::left && !input.nav_repeat)
                return Result::edge;
            return refuse();
        }
        index_ = index_at(row_, column, rtl);
        anchor_ = start(row_, index_, rtl);
        break;
    }
    case Direction::up:
        if (row_ == 0)
            return input.nav_repeat ? refuse() : Result::up;
        --row_;
        index_ = index_at(row_, anchor_, rtl);
        break;
    case Direction::down:
        if (row_ + 1 >= kRows)
            return refuse();
        ++row_;
        index_ = index_at(row_, anchor_, rtl);
        break;
    default:
        return Result::none;
    }
    feedback.play(audio::Cue::focus, 1.05f);
    return Result::moved;
}

Keyboard::Result Keyboard::act(Key key, ui::Feedback &feedback, std::string &text,
                               std::size_t limit) const
{
    const std::string before = text;
    switch (key)
    {
    case Key::character:
        type(text, std::string(1, character()), limit);
        break;
    case Key::space:
        if (!text.empty() && text.back() != ' ')
            type(text, " ", limit);
        break;
    case Key::erase:
        if (!text.empty())
        {
            std::size_t at = text.size() - 1;
            while (at > 0 && (static_cast<unsigned char>(text[at]) & 0xc0) == 0x80)
                --at;
            text.erase(at);
        }
        break;
    case Key::clear:
        text.clear();
        break;
    case Key::more:
        feedback.play(audio::Cue::open);
        return Result::more;
    }
    if (text == before)
    {
        feedback.play(audio::Cue::error, 1.0f, 0.0f, 0.6f);
        return Result::refused;
    }
    feedback.play(audio::Cue::select, 1.1f);
    return Result::typed;
}

bool Keyboard::type(std::string &text, std::string_view typed, std::size_t limit)
{
    bool changed = false;
    for (std::size_t at = 0; at < typed.size();)
    {
        const auto lead = static_cast<unsigned char>(typed[at]);
        const std::size_t length = std::min(sequence(lead), typed.size() - at);
        if (lead < 0x20 || lead == 0x7f || (lead & 0xc0) == 0x80)
        {
            ++at;
            continue;
        }
        if (text.size() + length > limit)
            break;
        text.append(typed.substr(at, length));
        changed = true;
        at += length;
    }
    return changed;
}

Rect Keyboard::key_rect(int row, int index, const Rect &area, bool rtl)
{
    const float step = kKeyW + kGap;
    const float left = rtl ? kWidth - area.x - width() : area.x; // on screen
    const int wide = span(row);
    const float w = static_cast<float>(wide) * kKeyW + static_cast<float>(wide - 1) * kGap;
    return {left + static_cast<float>(start(row, index, rtl)) * step,
            area.y + static_cast<float>(row) * (kKeyH + kGap), w, kKeyH};
}

void Keyboard::draw(gfx::DrawList &list, const ui::Fonts &fonts, const Rect &area, bool focused,
                    float pop) const
{
    const bool rtl = list.rtl_width() > 0.0f;
    const char *words[] = {tr("Space"), tr("keyboard key|Delete"), tr("keyboard key|Clear"),
                           tr("More characters")};
    for (int row = 0; row < kRows; ++row)
        for (int index = 0; index < keys_in(row); ++index)
        {
            Rect key = key_rect(row, index, area, rtl);
            if (rtl) // drawn through the mirror: where it lands is where it was placed
                key.x = list.rtl_width() - key.x - key.w;
            const bool here = focused && row == row_ && index == index_;
            if (here)
                draw_focus(list, key, metric::radius, FocusKind::small, pop);
            list.rounded_rect(key, metric::radius, here ? tone::cream : tone::s1);
            const Key kind = key_at(row, index);
            const Color ink = here ? tone::ink : tone::cream;
            if (kind == Key::character)
            {
                const char text[2] = {character_at(row, index), '\0'};
                ui::text(list, fonts.semibold, text, key.cx(), baseline_for(key.cy(), 30.0f),
                         30.0f, ink, gfx::Align::center);
                continue;
            }
            const char *word = kind == Key::space   ? words[0]
                               : kind == Key::erase ? words[1]
                               : kind == Key::clear ? words[2]
                                                    : words[3];
            // A long word steps down a size before it is cut.
            const float room = key.w - 20.0f;
            const float size =
                fonts.semibold.font->measure(word, metric::secondary) <= room ? metric::secondary
                                                                               : 20.0f;
            ui::text(list, fonts.semibold, fonts.semibold.font->fit(word, size, room), key.cx(),
                     baseline_for(key.cy(), size), size, ink, gfx::Align::center);
        }
}

} // namespace ptv::widgets
