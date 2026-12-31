// ProsperoTV - Chips: a row that keeps its focus by key while chips arrive, go or disable.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"
#include "tv/widgets/tokens.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ptv::widgets
{

enum class ChipState : std::uint8_t
{
    on,
    disabled, // skipped by navigation
    loading,  // a spinner after the label; still focusable
};

struct Chip
{
    std::string key; // stable: a source row id, a category, a type
    std::string label;
    ChipState state = ChipState::on;
};

struct ChipsStyle
{
    float height = metric::chip_h;
    float max_width = 280.0f;
    float text_size = metric::secondary;
    float pad = 26.0f;
    float gap = 18.0f;  // the ring of one never reaches the next
    float fade = 56.0f; // the edge with more chips beyond it
    bool follow = false; // the focused chip is the chosen one (a list's view)
    int least = 1;       // fewer chips than this: the row is hidden
};

// One row of chips, in logical order; a mirrored draw list flips it for RTL.
// - set() keeps the focused chip by key wherever it moves, and its x on screen until the next
//   move: chips arriving before it never move the ring.
// - A focused chip that goes or disables hands the focus to the next one that takes it (the
//   previous at the end), as widgets::ButtonGroup does.
class Chips
{
  public:
    ChipsStyle style;

    void set_bounds(const Rect &bounds)
    {
        bounds_ = bounds;
    }
    const Rect &bounds() const
    {
        return bounds_;
    }
    // Widths are measured with these fonts; set before set().
    void set_fonts(const ui::Fonts *fonts)
    {
        fonts_ = fonts;
    }
    void set(std::vector<Chip> chips);
    const std::vector<Chip> &chips() const
    {
        return chips_;
    }
    bool hidden() const
    {
        return static_cast<int>(chips_.size()) < style.least;
    }
    int find(std::string_view key) const;

    const std::string &selected() const
    {
        return selected_;
    }
    // The chosen chip; with style.follow the focus goes with it.
    void select(std::string_view key);
    const std::string &focused() const
    {
        return focused_;
    }
    int focus_index() const
    {
        return find(focused_);
    }
    // Focus on a chip, scrolled into view at once.
    void focus(std::string_view key);
    // An arrow, +1 next or -1 previous in logical order: false at the edge, where the screen
    // takes over. With style.follow the new chip is chosen too.
    bool move(int step);
    // L1 or R1: the next enabled chip after the chosen one, wrapping; flipped in RTL so it
    // follows the shoulder pressed on screen. False when no other chip takes it.
    bool cycle(int step, bool rtl);

    void update(float dt, bool reduce_motion);
    // `focused`: the row holds the screen's focus; `pop` the ring's arrival.
    void draw(gfx::DrawList &list, const ui::Fonts &fonts, bool focused, float pop,
              float clock) const;
    // A chip's place on screen, after the scroll.
    Rect chip_rect(int index) const;
    float scroll() const
    {
        return scroll_;
    }

  private:
    bool takes_focus(int index) const;
    float width_of(const Chip &chip) const;
    void measure();
    float left_of(int index) const;
    float content_width() const;
    void keep_in_view(bool snap);
    void hand_on(int from);

    std::vector<Chip> chips_;
    std::vector<float> widths_;
    std::string selected_, focused_;
    const ui::Fonts *fonts_ = nullptr;
    Rect bounds_{kMargin, 0.0f, kWidth - 2.0f * kMargin, metric::chip_h};
    float scroll_ = 0.0f, target_ = 0.0f;
};

// A small label chip, as wide as its text, centred on cy (details beside a hero). Returns its
// width; `dot` puts a status dot before the label, its meaning in the label.
float draw_tag(gfx::DrawList &list, const ui::Fonts &fonts, const ui::Theme &theme, float x,
               float cy, std::string_view label, const Color *dot = nullptr,
               float height = 40.0f);

} // namespace ptv::widgets
