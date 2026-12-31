// ProsperoTV - The hint bar: one per screen, at most six hints, shrunk as a unit to fit.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"
#include "ui/glyphs.hpp"

#include <array>
#include <span>
#include <string>

namespace ptv::widgets
{

// The hints of whatever has the controller: the top layer, else the screen. The App draws the
// one bar; a layer only fills it.
class HintBar
{
  public:
    static constexpr int kMost = 6;

    HintBar() = default;
    HintBar(const HintBar &) = delete;
    HintBar &operator=(const HintBar &) = delete;
    // Logs what was left out, once for each new set of hints left out.
    ~HintBar();

    // False, and left out, past six. A slash is logged: each action gets its own hint.
    bool add(ui::Button button, const char *label, ui::Button second = ui::Button::none);
    void clear()
    {
        count_ = 0;
        left_out_.clear();
    }
    int size() const
    {
        return count_;
    }
    bool left_out() const
    {
        return !left_out_.empty();
    }
    std::span<const ui::Hint> hints() const
    {
        return {hints_.data(), static_cast<std::size_t>(count_)};
    }
    // Along the bottom, ending at `right` (its start in RTL, the list mirrored), within `width`;
    // `two_rows` (larger text) puts the first half on a row above. Returns the widest row.
    float draw(gfx::DrawList &list, const ui::Fonts &fonts, float right, float width,
               bool two_rows) const;
    // What draw() would return.
    float measure(const ui::Fonts &fonts, float width, bool two_rows) const;

    // Bars drawn since the last reset: the one-bar tests.
    static unsigned drawn();
    static void reset_drawn();

  private:
    std::array<ui::Hint, kMost> hints_{};
    int count_ = 0;
    std::string left_out_;
};

// `layout` scaled down, glyphs, text and gaps together, until the hints fit `width`.
ui::HintLayout fit_hints(const ui::Fonts &fonts, std::span<const ui::Hint> hints,
                         ui::HintLayout layout, float width);

} // namespace ptv::widgets
