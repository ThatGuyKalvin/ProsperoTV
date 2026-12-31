// ProsperoTV - The hint bar: one per screen, at most six hints, shrunk as a unit to fit.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/hints.hpp"

#include "tv/diag.hpp"
#include "tv/widgets/tokens.hpp"

#include <algorithm>
#include <atomic>
#include <functional>
#include <cstring>

namespace ptv::widgets
{

namespace
{
std::atomic<unsigned> bars{0};
std::atomic<std::size_t> last_left_out{0};

ui::HintLayout base_layout()
{
    ui::HintLayout layout;
    layout.size = 36.0f;
    layout.text_size = 23.0f;
    layout.cy = kHintsY;
    layout.item_gap = 34.0f;
    return layout;
}
} // namespace

HintBar::~HintBar()
{
    // The bar is filled every frame: the same set is told once.
    const std::size_t key = left_out_.empty() ? 0 : std::hash<std::string>{}(left_out_);
    if (last_left_out.exchange(key, std::memory_order_relaxed) != key && key != 0)
        diag::event("hint left out: %s", left_out_.c_str());
}

bool HintBar::add(ui::Button button, const char *label, ui::Button second)
{
    if (label == nullptr || count_ == kMost)
    {
        left_out_ += left_out_.empty() ? "" : ", ";
        left_out_ += label != nullptr ? label : "?";
        return false;
    }
    if (std::strchr(label, '/') != nullptr)
        diag::event("hint with a slash: %s", label);
    hints_[static_cast<std::size_t>(count_++)] = {button, label, second};
    return true;
}

float HintBar::draw(gfx::DrawList &list, const ui::Fonts &fonts, float right, float width,
                    bool two_rows) const
{
    if (count_ == 0)
        return 0.0f;
    bars.fetch_add(1, std::memory_order_relaxed);
    const ui::HintLayout layout = base_layout();
    const std::span<const ui::Hint> all = hints();
    if (two_rows && count_ > 4)
    {
        list.rounded_rect({0, 962, kWidth, 118}, 0, tone::night);
        const std::size_t first = static_cast<std::size_t>(count_ + 1) / 2;
        // One scale for both rows: the bar shrinks as a unit.
        const ui::HintLayout top = fit_hints(fonts, all.first(first), layout, width);
        const ui::HintLayout bottom = fit_hints(fonts, all.subspan(first), layout, width);
        ui::HintLayout both = top.size < bottom.size ? top : bottom;
        both.cy = 982.0f;
        float widest = ui::draw_hints(list, fonts, ui::GlyphStyle::dark(), all.data(),
                                      static_cast<int>(first), right, true, both);
        both.cy = kHintsY;
        widest = std::max(widest, ui::draw_hints(list, fonts, ui::GlyphStyle::dark(),
                                                 all.data() + first,
                                                 count_ - static_cast<int>(first), right, true,
                                                 both));
        return widest;
    }
    return ui::draw_hints(list, fonts, ui::GlyphStyle::dark(), all.data(), count_, right, true,
                          fit_hints(fonts, all, layout, width));
}

float HintBar::measure(const ui::Fonts &fonts, float width, bool two_rows) const
{
    if (count_ == 0)
        return 0.0f;
    const ui::HintLayout layout = base_layout();
    const std::span<const ui::Hint> all = hints();
    if (two_rows && count_ > 4)
    {
        const std::size_t first = static_cast<std::size_t>(count_ + 1) / 2;
        const ui::HintLayout top = fit_hints(fonts, all.first(first), layout, width);
        const ui::HintLayout bottom = fit_hints(fonts, all.subspan(first), layout, width);
        const ui::HintLayout both = top.size < bottom.size ? top : bottom;
        return std::max(
            ui::measure_hints(fonts, all.data(), static_cast<int>(first), both),
            ui::measure_hints(fonts, all.data() + first, count_ - static_cast<int>(first), both));
    }
    return ui::measure_hints(fonts, all.data(), count_, fit_hints(fonts, all, layout, width));
}

unsigned HintBar::drawn()
{
    return bars.load(std::memory_order_relaxed);
}

void HintBar::reset_drawn()
{
    bars.store(0, std::memory_order_relaxed);
}

ui::HintLayout fit_hints(const ui::Fonts &fonts, std::span<const ui::Hint> hints,
                         ui::HintLayout layout, float width)
{
    const int count = static_cast<int>(hints.size());
    // The gaps beside each glyph keep their size, so a few passes close in on the width.
    for (int pass = 0; pass < 4; ++pass)
    {
        const float measured = ui::measure_hints(fonts, hints.data(), count, layout);
        if (measured <= width || measured <= 0.0f)
            break;
        const float scale = width / measured * 0.99f;
        layout.size *= scale;
        layout.text_size *= scale;
        layout.item_gap *= scale;
    }
    return layout;
}

} // namespace ptv::widgets
