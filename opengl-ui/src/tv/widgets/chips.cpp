// ProsperoTV - Chips: a row that keeps its focus by key while chips arrive, go or disable.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/chips.hpp"

#include "tv/widgets/button.hpp"
#include "tv/widgets/focus.hpp"

#include <algorithm>
#include <cmath>

namespace ptv::widgets
{

namespace
{
constexpr float kCheck = 22.0f; // the check mark's box, and its gap to the label
constexpr float kSpinner = 9.0f;
} // namespace

int Chips::find(std::string_view key) const
{
    for (std::size_t i = 0; i < chips_.size(); ++i)
        if (chips_[i].key == key)
            return static_cast<int>(i);
    return -1;
}

bool Chips::takes_focus(int index) const
{
    return index >= 0 && index < static_cast<int>(chips_.size()) &&
           chips_[static_cast<std::size_t>(index)].state != ChipState::disabled;
}

float Chips::width_of(const Chip &chip) const
{
    float width = 2.0f * style.pad;
    if (fonts_ != nullptr && fonts_->semibold.font != nullptr)
        width += fonts_->semibold.measure(chip.label, style.text_size);
    if (chip.key == selected_)
        width += kCheck + 10.0f;
    if (chip.state == ChipState::loading)
        width += 2.0f * kSpinner + 12.0f;
    return std::min(width, style.max_width);
}

float Chips::left_of(int index) const
{
    float x = 0.0f;
    for (int i = 0; i < index && i < static_cast<int>(widths_.size()); ++i)
        x += widths_[static_cast<std::size_t>(i)] + style.gap;
    return x;
}

float Chips::content_width() const
{
    return widths_.empty() ? 0.0f
                           : left_of(static_cast<int>(widths_.size()) - 1) + widths_.back();
}

void Chips::measure()
{
    widths_.clear();
    for (const Chip &chip : chips_)
        widths_.push_back(width_of(chip));
}

void Chips::set(std::vector<Chip> chips)
{
    const int old = focus_index();
    const float old_left = old >= 0 ? left_of(old) : 0.0f;
    std::vector<std::string> before;
    for (const Chip &chip : chips_)
        before.push_back(chip.key);
    chips_ = std::move(chips);
    if (find(selected_) < 0 && !chips_.empty() && style.follow)
        selected_ = chips_.front().key;
    measure();
    const int now = focus_index();
    if (now >= 0 && takes_focus(now))
    {
        // The same chip, at the same x until the next move (S21), which brings the scroll back
        // in range; a glide on its way goes on.
        const float moved = left_of(now) - old_left;
        scroll_ = std::max(0.0f, scroll_ + moved);
        target_ = std::max(0.0f, target_ + moved);
        return;
    }
    // Gone: its neighbour in the old order that is still here, else the nearest place.
    int from = std::max(find(selected_), 0);
    if (now >= 0)
        from = now;
    else if (old >= 0)
    {
        from = static_cast<int>(chips_.size());
        for (std::size_t i = static_cast<std::size_t>(old) + 1; i < before.size(); ++i)
            if (const int at = find(before[i]); at >= 0)
            {
                from = at;
                break;
            }
    }
    hand_on(from);
}

void Chips::hand_on(int from)
{
    const int count = static_cast<int>(chips_.size());
    int next = -1;
    for (int i = std::max(from, 0); i < count && next < 0; ++i)
        if (takes_focus(i))
            next = i;
    for (int i = std::min(from, count) - 1; i >= 0 && next < 0; --i)
        if (takes_focus(i))
            next = i;
    focused_ = next >= 0 ? chips_[static_cast<std::size_t>(next)].key : std::string();
    if (style.follow && next >= 0 && selected_ != focused_)
    {
        selected_ = focused_;
        measure(); // the check mark moved
    }
    keep_in_view(false);
}

void Chips::select(std::string_view key)
{
    if (selected_ == key)
        return;
    selected_ = std::string(key);
    measure();
    if (style.follow && find(key) >= 0)
    {
        focused_ = selected_;
        keep_in_view(false); // an arrow glides
    }
}

void Chips::focus(std::string_view key)
{
    if (find(key) < 0)
        return;
    focused_ = std::string(key);
    keep_in_view(true);
}

bool Chips::move(int step)
{
    for (int i = focus_index() + step; i >= 0 && i < static_cast<int>(chips_.size()); i += step)
        if (takes_focus(i))
        {
            focused_ = chips_[static_cast<std::size_t>(i)].key;
            if (style.follow)
                select(focused_);
            keep_in_view(false);
            return true;
        }
    return false;
}

bool Chips::cycle(int step, bool rtl)
{
    const int count = static_cast<int>(chips_.size());
    if (count == 0)
        return false;
    if (rtl)
        step = -step;
    const int from = std::max(find(selected_), 0);
    for (int n = 1; n < count; ++n)
    {
        const int i = ((from + step * n) % count + count) % count;
        if (takes_focus(i))
        {
            select(chips_[static_cast<std::size_t>(i)].key);
            focused_ = selected_;
            keep_in_view(false);
            return true;
        }
    }
    return false;
}

void Chips::keep_in_view(bool snap)
{
    const int at = focus_index();
    const float room = bounds_.w;
    const float most = std::max(0.0f, content_width() - room);
    if (at >= 0)
    {
        // The ring and the fade stay clear of the edges.
        const float left = left_of(at), right = left + widths_[static_cast<std::size_t>(at)];
        const float margin = std::min(style.fade, room * 0.25f);
        if (left - target_ < (at > 0 ? margin : 0.0f))
            target_ = left - (at > 0 ? margin : 0.0f);
        else if (right - target_ > room - (at + 1 < static_cast<int>(chips_.size()) ? margin : 0))
            target_ = right - room + (at + 1 < static_cast<int>(chips_.size()) ? margin : 0.0f);
    }
    target_ = std::clamp(target_, 0.0f, most);
    scroll_ = std::clamp(scroll_, 0.0f, most); // chips at the end may have gone
    if (snap)
        scroll_ = target_;
}

void Chips::update(float dt, bool reduce_motion)
{
    if (reduce_motion || std::fabs(target_ - scroll_) < 0.5f)
        scroll_ = target_;
    else
        scroll_ += (target_ - scroll_) * std::min(1.0f, dt * motion::spring_omega);
}

Rect Chips::chip_rect(int index) const
{
    if (index < 0 || index >= static_cast<int>(widths_.size()))
        return {};
    return {bounds_.x + left_of(index) - scroll_, bounds_.cy() - style.height * 0.5f,
            widths_[static_cast<std::size_t>(index)], style.height};
}

void Chips::draw(gfx::DrawList &list, const ui::Fonts &fonts, bool focused, float pop,
                 float clock) const
{
    if (hidden())
        return;
    const float left = bounds_.x, right = bounds_.x + bounds_.w;
    const bool more_left = scroll_ > 0.5f;
    const bool more_right = content_width() - scroll_ > bounds_.w + 0.5f;
    const int at = focus_index();
    const float reach = focus_reach(FocusKind::small);
    list.push_clip({left - reach, bounds_.cy() - style.height * 0.5f - reach, bounds_.w + 2 * reach,
                    style.height + 2 * reach});
    for (int i = 0; i < static_cast<int>(chips_.size()); ++i)
    {
        const Rect r = chip_rect(i);
        if (r.x + r.w <= left || r.x >= right)
            continue;
        const Chip &chip = chips_[static_cast<std::size_t>(i)];
        // Chips under an edge with more beyond it fade out towards it.
        float alpha = 1.0f;
        if (more_left)
            alpha = std::min(alpha, std::clamp((r.x - left) / style.fade, 0.25f, 1.0f));
        if (more_right)
            alpha = std::min(alpha, std::clamp((right - r.x - r.w) / style.fade, 0.25f, 1.0f));
        const bool chosen = chip.key == selected_;
        const bool off = chip.state == ChipState::disabled;
        const bool here = focused && i == at;
        list.push_opacity(alpha);
        const float radius = r.h * 0.5f;
        if (here)
            draw_focus(list, r, radius, FocusKind::small, pop);
        if (off)
            list.bordered_rect(r, radius, kClear, metric::border, tone::disabled_line);
        else
            list.bordered_rect(r, radius, chosen ? tone::selected : here ? tone::s2 : tone::s1,
                               metric::border, tone::line);
        const Color ink = off ? tone::disabled_text : chosen || here ? tone::cream : tone::muted;
        float x = r.x + style.pad;
        if (chosen)
        {
            // A check mark in the accent: chosen is never the colour alone. Its shape is not
            // mirrored in RTL (mirrored, it reads as a chevron).
            const float cy = r.cy();
            const bool flip = list.rtl_width() > 0.0f;
            const auto at = [&](float dx) { return flip ? x + kCheck - dx : x + dx; };
            list.line(at(2.0f), cy + 1.0f, at(8.0f), cy + 7.0f, 3.0f, tone::accent);
            list.line(at(8.0f), cy + 7.0f, at(kCheck - 2.0f), cy - 7.0f, 3.0f, tone::accent);
            x += kCheck + 10.0f;
        }
        float room = r.x + r.w - style.pad - x;
        if (chip.state == ChipState::loading)
            room -= 2.0f * kSpinner + 12.0f;
        const std::string label = fonts.semibold.font->fit(chip.label, style.text_size, room);
        const float drawn = ui::text(list, fonts.semibold, label, x,
                                     baseline_for(r.cy(), style.text_size), style.text_size, ink);
        if (chip.state == ChipState::loading)
            draw_busy(list, x + drawn + 12.0f + kSpinner, r.cy(), kSpinner, tone::muted, clock,
                      false);
        list.pop_opacity();
    }
    list.pop_clip();
}

float draw_tag(gfx::DrawList &list, const ui::Fonts &fonts, const ui::Theme &theme, float x,
               float cy, std::string_view label, const Color *dot, float height)
{
    constexpr float kSize = 19.0f;
    const float lead = dot != nullptr ? 36.0f : 17.0f;
    const float width = fonts.semibold.measure(label, kSize) + lead + 17.0f + (dot ? 1.0f : 0.0f);
    const Rect chip{x, cy - height * 0.5f, width, height};
    list.rounded_rect(chip, height * 0.5f, dot != nullptr ? kWhite.with_alpha(0.09f)
                                                          : theme.surface_high);
    list.bordered_rect(chip, height * 0.5f, kClear, metric::border,
                       dot != nullptr ? kWhite.with_alpha(0.16f) : theme.outline);
    if (dot != nullptr)
    {
        list.glow({chip.x + 16.0f, cy - 5.0f, 10.0f, 10.0f}, 5.0f, 8.0f, dot->with_alpha(0.5f));
        list.circle(chip.x + 21.0f, cy, 5.0f, *dot);
    }
    ui::text(list, fonts.semibold, label, chip.x + lead, baseline_for(cy, kSize), kSize,
             theme.text);
    return width;
}

} // namespace ptv::widgets
