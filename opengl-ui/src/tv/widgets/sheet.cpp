// ProsperoTV - The sheet, and the frame of a wide layer.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/sheet.hpp"

#include "tv/i18n.hpp"
#include "tv/widgets/motion.hpp"
#include "tv/widgets/tokens.hpp"
#include "ui/components/overlay.hpp"

#include <algorithm>
#include <cmath>

namespace ptv::widgets
{
namespace
{
constexpr float kGap = 10.0f;
constexpr float kTitleY = 128.0f;   // baselines
constexpr float kSubtitleY = 172.0f;
constexpr float kSubtitleLine = 32.0f;
constexpr float kTitleSize = 36.0f;
constexpr float kScrim = 0.55f;
} // namespace

void LayerMotion::update(float dt, bool reduce_motion)
{
    if (reduce_motion || motion::panel <= 0.0f)
    {
        value_ = target_;
        return;
    }
    const float step = std::max(0.0f, dt) / motion::panel;
    value_ = value_ < target_ ? std::min(target_, value_ + step) : std::max(target_, value_ - step);
}

float LayerMotion::value() const
{
    const float t = std::clamp(value_, 0.0f, 1.0f);
    return 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
}

// ---- the sheet ----

void Sheet::open(std::string title, std::string subtitle, std::vector<MenuItem> items, int focus)
{
    show(std::move(title), std::move(subtitle), std::move(items), focus);
    open_ = true;
    chosen_ = -1;
    motion_.show();
}

void Sheet::show(std::string title, std::string subtitle, std::vector<MenuItem> items, int focus)
{
    title_ = std::move(title);
    subtitle_ = std::move(subtitle);
    items_ = std::move(items);
    measure();
    top_ = 0;
    focus_ = -1;
    set_focus(focus);
}

std::vector<std::string> Sheet::subtitle_lines(const ui::Fonts &fonts) const
{
    if (subtitle_.empty() || fonts.regular.font == nullptr)
        return {subtitle_};
    // Two lines at most: a long German note wraps, then ends in an ellipsis.
    const float width = kWidth - kPad - kEndPad;
    std::vector<std::string> lines = fonts.regular.font->wrap(subtitle_, metric::secondary, width);
    if (lines.size() > 2)
    {
        std::string rest = lines[1];
        for (std::size_t i = 2; i < lines.size(); ++i)
            rest += ' ' + lines[i];
        lines.resize(2);
        lines[1] = fonts.regular.font->fit(rest, metric::secondary, width);
    }
    if (lines.empty())
        lines.emplace_back();
    return lines;
}

void Sheet::measure()
{
    subtitle_lines_ =
        fonts_ ? std::max<int>(1, static_cast<int>(subtitle_lines(*fonts_).size())) : 1;
}

void Sheet::set_items(std::vector<MenuItem> items)
{
    const int place = focus_;
    const MenuItem *before = focused();
    const int id = before ? before->id : 0;
    const bool had = before != nullptr;
    items_ = std::move(items);
    int found = -1;
    if (had)
        for (std::size_t i = 0; i < items_.size(); ++i)
            if (items_[i].id == id && focusable(items_[i]))
            {
                found = static_cast<int>(i);
                break;
            }
    if (found >= 0)
    {
        focus_ = found;
        keep_in_view();
        return;
    }
    // Gone or disabled: a neighbour, the next first.
    focus_ = -1;
    const int from = std::clamp(place, 0, std::max(0, static_cast<int>(items_.size()) - 1));
    if (!items_.empty() && focusable(items_[static_cast<std::size_t>(from)]))
        focus_ = from;
    else if (const int next = step(from, 1); next >= 0)
        focus_ = next;
    else
        focus_ = step(from, -1);
    top_ = std::min(top_, std::max(0, static_cast<int>(items_.size()) - 1));
    keep_in_view();
}

void Sheet::set_focus(int index)
{
    if (index >= 0 && static_cast<std::size_t>(index) < items_.size() &&
        focusable(items_[static_cast<std::size_t>(index)]))
        focus_ = index;
    else
        focus_ = step(-1, 1);
    keep_in_view();
}

const MenuItem *Sheet::focused() const
{
    return focus_ >= 0 && static_cast<std::size_t>(focus_) < items_.size()
               ? &items_[static_cast<std::size_t>(focus_)]
               : nullptr;
}

void Sheet::close()
{
    open_ = false;
    motion_.hide();
}

void Sheet::dismiss()
{
    close();
    motion_.snap();
}

int Sheet::step(int from, int direction) const
{
    for (int i = from + direction; i >= 0 && static_cast<std::size_t>(i) < items_.size();
         i += direction)
        if (focusable(items_[static_cast<std::size_t>(i)]))
            return i;
    return -1;
}

SheetEvent Sheet::handle(const InputFrame &input, ui::Feedback &feedback)
{
    if (!open_)
        return SheetEvent::none;
    if (motion::pressed(input))
        motion_.snap();
    if (input.is_pressed(Action::back) || input.is_pressed(Action::menu))
    {
        close();
        feedback.play(audio::Cue::back);
        return SheetEvent::closed;
    }
    if (input.is_pressed(Action::confirm))
    {
        if (focus_ < 0)
        {
            feedback.play(audio::Cue::error, 1.0f, 0.0f, 0.6f);
            return SheetEvent::refused;
        }
        chosen_ = focus_;
        if (!items_[static_cast<std::size_t>(focus_)].stay)
            close();
        feedback.play(audio::Cue::select);
        return SheetEvent::chosen;
    }
    if (input.nav == Direction::up || input.nav == Direction::down)
    {
        const int next = step(focus_, input.nav == Direction::up ? -1 : 1);
        if (next < 0)
        {
            if (!input.nav_repeat)
                feedback.play(audio::Cue::error, 1.0f, 0.0f, 0.6f);
            return SheetEvent::refused;
        }
        focus_ = next;
        keep_in_view();
        feedback.play(audio::Cue::focus);
        return SheetEvent::moved;
    }
    return SheetEvent::none;
}

void Sheet::update(float dt, bool reduce_motion)
{
    motion_.update(dt, reduce_motion);
}

Rect Sheet::panel()
{
    return {ptv::kWidth - kWidth, 0.0f, kWidth, ptv::kHeight};
}

float Sheet::header() const
{
    return subtitle_.empty() ? kTitleY + 44.0f
                             : kSubtitleY + 38.0f + (subtitle_lines_ - 1) * kSubtitleLine;
}

Rect Sheet::body() const
{
    const Rect p = panel();
    const float top = header();
    return {p.x + kPad, top, p.w - kPad - kEndPad, kBottom - top};
}

void Sheet::keep_in_view()
{
    if (focus_ < 0)
        return;
    top_ = std::clamp(top_, 0, focus_);
    // Down until the focused item fits; a header just above it comes along.
    const float room = body().h;
    const auto fits = [&]
    {
        float used = 0.0f;
        for (int i = top_; i <= focus_; ++i)
            used += item_height(items_[static_cast<std::size_t>(i)]) + kGap;
        return used - kGap <= room;
    };
    while (top_ < focus_ && !fits())
        ++top_;
    if (top_ == focus_ && top_ > 0 && items_[static_cast<std::size_t>(top_ - 1)].header)
        --top_;
    if (top_ > 0 && focus_ == step(-1, 1))
        top_ = 0; // the first item: the headers above it too
}

Rect Sheet::item_rect(int index) const
{
    if (index < top_ || static_cast<std::size_t>(index) >= items_.size())
        return {};
    const Rect area = body();
    float y = area.y;
    for (int i = top_; i < index; ++i)
        y += item_height(items_[static_cast<std::size_t>(i)]) + kGap;
    const float h = item_height(items_[static_cast<std::size_t>(index)]);
    if (y + h > area.y + area.h + 0.5f)
        return {};
    return {area.x, y, area.w, h};
}

float Sheet::slide() const
{
    return (1.0f - motion_.value()) * (kWidth + 40.0f);
}

void Sheet::draw(gfx::DrawList &list, const ui::Fonts &fonts, float pop, bool focused,
                 const std::function<void(gfx::DrawList &, const Rect &)> &content) const
{
    if (!visible())
        return;
    const float amount = motion_.value();
    list.rounded_rect({0.0f, 0.0f, ptv::kWidth, ptv::kHeight}, 0.0f,
                      tone::night.with_alpha(kScrim * amount));
    list.push_transform(1.0f, 0.0f, 0.0f, slide(), 0.0f);
    const Rect p = panel();
    // Attached: the panel runs on past the screen's edges, so only its inner edge is rounded.
    const Rect shape{p.x, p.y - 60.0f, p.w + 120.0f, p.h + 120.0f};
    list.shadow(shape, metric::radius_card, metric::shadow_blur, tone::panel_shadow);
    list.bordered_rect(shape, metric::radius_card, tone::sheet, metric::border, tone::line);
    const float width = p.w - kPad - kEndPad;
    ui::text(list, fonts.semibold, fonts.semibold.font->fit(title_, kTitleSize, width),
             p.x + kPad, kTitleY, kTitleSize, tone::cream);
    if (!subtitle_.empty())
    {
        const std::vector<std::string> lines = subtitle_lines(fonts);
        for (std::size_t i = 0; i < lines.size(); ++i)
            ui::text(list, fonts.regular, fonts.regular.font->fit(lines[i], metric::secondary, width),
                     p.x + kPad, kSubtitleY + static_cast<float>(i) * kSubtitleLine,
                     metric::secondary, tone::muted);
    }
    if (content)
        content(list, body());
    for (int i = top_; static_cast<std::size_t>(i) < items_.size(); ++i)
    {
        const Rect r = item_rect(i);
        if (r.h <= 0.0f)
            break;
        draw_item(list, fonts, r, items_[static_cast<std::size_t>(i)], focused && i == focus_,
                  pop);
    }
    list.pop_transform();
}

void Sheet::hints(HintBar &bar, const char *cross) const
{
    if (focus_ >= 0 && cross != nullptr)
        bar.add(ui::Button::cross, cross);
    bar.add(ui::Button::circle, tr("Back"));
}

// ---- a wide layer ----

void Panel::handle(const InputFrame &input)
{
    if (motion::pressed(input))
        motion_.snap();
}

void Panel::begin(ui::Canvas &canvas, const ui::Theme &theme, const Rect &panel,
                  const PanelLook &look, float amount)
{
    gfx::DrawList &list = canvas.list;
    const float shown = std::clamp(amount, 0.0f, 1.0f);
    if (look.scrim > 0.0f)
        list.rounded_rect({0.0f, 0.0f, ptv::kWidth, ptv::kHeight}, 0.0f,
                          tone::night.with_alpha(look.scrim * shown));
    list.push_opacity(shown);
    list.push_transform(0.96f + 0.04f * shown, panel.cx(), panel.cy(), 0.0f, 0.0f);
    if (look.glass && canvas.glass != 0)
        ui::draw_overlay_panel(canvas, theme, panel, true, 0.55f, look.radius);
    else if (look.glass)
    {
        list.shadow({panel.x, panel.y + metric::shadow_offset, panel.w, panel.h}, look.radius,
                    metric::shadow_blur, tone::panel_shadow);
        list.rounded_rect(panel, look.radius, tone::panel.with_alpha(0.66f));
        list.bordered_rect(panel, look.radius, kClear, metric::border, tone::light);
    }
    else
        list.rounded_rect(panel, look.radius, look.fill);
}

void Panel::end(gfx::DrawList &list)
{
    list.pop_transform();
    list.pop_opacity();
}

} // namespace ptv::widgets
