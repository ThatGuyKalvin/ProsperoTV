// ProsperoTV - Letter jump.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/letter_jump.hpp"

#include "tv/i18n.hpp"
#include "tv/widgets/focus.hpp"
#include "tv/widgets/tokens.hpp"

#include <algorithm>
#include <cstdlib>

namespace ptv::widgets
{

namespace
{
constexpr int kRows = (kLetterCount + LetterJump::kColumns - 1) / LetterJump::kColumns;
constexpr float kPad = 40.0f;
constexpr float kTitle = 64.0f; // the title's band above the keys
constexpr float kKeysW =
    LetterJump::kColumns * LetterJump::kKey + (LetterJump::kColumns - 1) * LetterJump::kGap;
constexpr float kKeysH = kRows * LetterJump::kKey + (kRows - 1) * LetterJump::kGap;
} // namespace

void LetterJump::open(int current, const std::array<bool, kLetterCount> &leads)
{
    leads_ = leads;
    // current < 0: the list is on a row without a letter ("Browse all").
    current_ = current >= 0 && current < kLetterCount ? current : -1;
    focus_ = std::max(current_, 0);
    const int from = focus_;
    if (!leads_[static_cast<std::size_t>(focus_)])
    {
        // The nearest letter that leads somewhere, the later one on a tie.
        for (int away = 1; away < kLetterCount; ++away)
        {
            if (from + away < kLetterCount && leads_[static_cast<std::size_t>(from + away)])
            {
                focus_ = from + away;
                break;
            }
            if (from - away >= 0 && leads_[static_cast<std::size_t>(from - away)])
            {
                focus_ = from - away;
                break;
            }
        }
    }
    open_ = true;
}

// Within the row: its ends stop the focus, as no list wraps.
int LetterJump::step_across(int step) const
{
    const int first = focus_ / kColumns * kColumns;
    const int end = std::min(first + kColumns, kLetterCount);
    for (int at = focus_ + step; at >= first && at < end; at += step)
        if (leads_[static_cast<std::size_t>(at)])
            return at;
    return -1;
}

// The nearest letter that leads somewhere in the next row that has one.
int LetterJump::step_rows(int step) const
{
    const int column = focus_ % kColumns;
    for (int row = focus_ / kColumns + step; row >= 0 && row < kRows; row += step)
    {
        int best = -1;
        for (int at = row * kColumns; at < std::min((row + 1) * kColumns, kLetterCount); ++at)
            if (leads_[static_cast<std::size_t>(at)] &&
                (best < 0 || std::abs(at % kColumns - column) < std::abs(best % kColumns - column)))
                best = at;
        if (best >= 0)
            return best;
    }
    return -1;
}

int LetterJump::handle(const InputFrame &input, ui::Feedback &feedback)
{
    if (!open_)
        return -1;
    if (input.is_pressed(Action::confirm))
    {
        if (!leads_[static_cast<std::size_t>(focus_)])
            return -1;
        feedback.play(audio::Cue::select);
        open_ = false;
        return focus_;
    }
    Direction nav = input.nav;
    // The app turns arrows round for a mirrored layout; these keys are not mirrored.
    if (interface_rtl() && (nav == Direction::left || nav == Direction::right))
        nav = nav == Direction::left ? Direction::right : Direction::left;
    int next = -1;
    switch (nav)
    {
    case Direction::left:
        next = step_across(-1);
        break;
    case Direction::right:
        next = step_across(1);
        break;
    case Direction::up:
        next = step_rows(-1);
        break;
    case Direction::down:
        next = step_rows(1);
        break;
    default:
        return -1;
    }
    if (next < 0)
    {
        if (!input.nav_repeat)
            feedback.play(audio::Cue::error, 1.0f, 0.0f, 0.6f);
        return -1;
    }
    focus_ = next;
    feedback.play(audio::Cue::focus, 1.1f - 0.008f * static_cast<float>(focus_));
    return -1;
}

bool LetterJump::back()
{
    if (!open_)
        return false;
    open_ = false;
    return true;
}

Rect LetterJump::panel()
{
    const float w = kKeysW + 2.0f * kPad;
    const float h = kKeysH + 2.0f * kPad + kTitle;
    return {(kWidth - w) * 0.5f, (kHeight - h) * 0.5f, w, h};
}

Rect LetterJump::key_rect(int letter) const
{
    const Rect p = panel();
    const int row = letter / kColumns, column = letter % kColumns;
    return {p.x + kPad + static_cast<float>(column) * (kKey + kGap),
            p.y + kPad + kTitle + static_cast<float>(row) * (kKey + kGap), kKey, kKey};
}

void LetterJump::draw(gfx::DrawList &list, const ui::Fonts &fonts, std::string_view title,
                      float pop, std::string_view note) const
{
    if (!open_)
        return;
    const Rect p = panel();
    list.shadow({p.x, p.y + metric::shadow_offset, p.w, p.h}, metric::radius_card,
                metric::shadow_blur, tone::panel_shadow);
    list.bordered_rect(p, metric::radius_card, tone::sheet, metric::border, tone::line);
    const float title_y = p.y + kPad + (note.empty() ? 14.0f : 0.0f);
    ui::text(list, fonts.semibold, fonts.semibold.font->fit(title, metric::body, kKeysW), p.cx(),
             baseline_for(title_y, metric::body), metric::body, tone::cream, gfx::Align::center);
    if (!note.empty())
        ui::text(list, fonts.regular, fonts.regular.font->fit(note, metric::secondary, kKeysW),
                 p.cx(), baseline_for(title_y + 32.0f, metric::secondary), metric::secondary,
                 tone::muted, gfx::Align::center);
    // Latin order in every language (the keys are not mirrored).
    gfx::ScopedRtl latin(list, 0.0f);
    for (int letter = 0; letter < kLetterCount; ++letter)
    {
        const Rect key = key_rect(letter);
        const bool leads = leads_[static_cast<std::size_t>(letter)];
        const bool here = letter == focus_;
        if (here)
            draw_focus(list, key, metric::radius, FocusKind::small, pop);
        // A letter with nothing under it: an outline only, and it never takes the focus.
        if (here || leads)
            list.rounded_rect(key, metric::radius, here ? tone::cream : tone::s2);
        else
            list.bordered_rect(key, metric::radius, kClear, metric::border, tone::disabled_line);
        const char text[2] = {letter_char(letter), '\0'};
        ui::text(list, fonts.semibold, text, key.cx(), baseline_for(key.cy(), 32.0f), 32.0f,
                 here    ? tone::ink
                 : leads ? tone::cream
                         : tone::disabled_text,
                 gfx::Align::center);
        // Where the list is now, while the focus is elsewhere.
        if (letter == current_ && !here)
            list.rounded_rect({key.cx() - 12.0f, key.y + key.h - 12.0f, 24.0f, 4.0f}, 2.0f,
                              tone::accent);
    }
}

} // namespace ptv::widgets
