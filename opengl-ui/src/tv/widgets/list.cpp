// ProsperoTV - Windowed lists.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/list.hpp"

#include "tv/widgets/focus.hpp"
#include "tv/widgets/tokens.hpp"

#include <algorithm>

namespace ptv::widgets
{

// ---- Window ------------------------------------------------------------------------------------

void Window::set_shape(int columns, int rows_in_view)
{
    columns_ = std::max(columns, 1);
    rows_ = std::max(rows_in_view, 1);
    top_ = top_ / static_cast<std::size_t>(columns_) * static_cast<std::size_t>(columns_);
    clamp_top();
}

void Window::clamp_top()
{
    const auto across = static_cast<std::size_t>(columns_);
    const std::size_t rows = (count_ + across - 1) / across;
    const std::size_t last_top = rows > static_cast<std::size_t>(rows_) ? rows - rows_ : 0;
    std::size_t top_row = std::min(top_ / across, last_top);
    const std::size_t row = focus_ / across;
    if (row < top_row)
        top_row = row;
    else if (row >= top_row + static_cast<std::size_t>(rows_))
        top_row = row - static_cast<std::size_t>(rows_) + 1;
    top_ = top_row * across;
}

void Window::set_count(std::size_t count)
{
    count_ = count;
    focus_ = count_ == 0 ? 0 : std::min(focus_, count_ - 1);
    clamp_top();
}

void Window::set_focus(std::size_t index)
{
    if (count_ == 0)
        return;
    index = std::min(index, count_ - 1);
    if (index != focus_)
        travel_ = index > focus_ ? 1 : -1;
    focus_ = index;
    clamp_top();
}

void Window::place(std::size_t index, int offset)
{
    if (count_ == 0)
        return;
    index = std::min(index, count_ - 1);
    const auto across = static_cast<std::size_t>(columns_);
    const std::size_t row = index / across;
    const auto above = static_cast<std::size_t>(std::clamp(offset, 0, rows_ - 1));
    focus_ = index;
    travel_ = 0; // a jump: no side to read ahead on yet
    top_ = (row > above ? row - above : 0) * across;
    clamp_top();
}

void Window::set_top(std::size_t index)
{
    top_ = index / static_cast<std::size_t>(columns_) * static_cast<std::size_t>(columns_);
    clamp_top();
}

Window::Range Window::visible() const
{
    return {std::min(top_, count_), std::min(top_ + page(), count_)};
}

Window::Range Window::wanted() const
{
    Range range = visible();
    const auto across = static_cast<std::size_t>(columns_);
    const std::size_t before = across + (travel_ < 0 ? page() : 0);
    const std::size_t after = across + (travel_ < 0 ? 0 : page());
    range.first = range.first > before ? range.first - before : 0;
    range.end = std::min(range.end + after, count_);
    // What a glide still shows, while it is near: a far one is a jump and snaps.
    const std::size_t near = 2 * page();
    if (shown_.end > shown_.first && shown_.end + near >= range.first &&
        shown_.first <= range.end + near)
    {
        range.first = std::min(range.first, shown_.first);
        range.end = std::min(std::max(range.end, shown_.end), count_);
    }
    return range;
}

std::vector<ArtAsk> Window::art() const
{
    std::vector<ArtAsk> urls;
    ArtPriority priority = ArtPriority::focused;
    const auto add = [&](std::size_t first, std::size_t end)
    {
        for (std::size_t i = first; i < end; ++i)
            if (const RowView *view = row(i);
                view != nullptr && !view->art.empty() &&
                std::none_of(urls.begin(), urls.end(),
                             [&](const ArtAsk &ask) { return ask.url == view->art; }))
                urls.push_back({view->art, priority});
    };
    const Range all = wanted(), seen = visible();
    const auto across = static_cast<std::size_t>(columns_);
    add(focus_, focus_ + 1);
    priority = ArtPriority::visible;
    add(seen.first, seen.end);
    if (shown_.end > shown_.first)
        add(std::max(shown_.first, all.first), std::min(shown_.end, all.end));
    priority = ArtPriority::prefetch;
    const std::size_t above = seen.first > across ? seen.first - across : 0;
    add(std::max(above, all.first), seen.first);
    add(seen.end, std::min(seen.end + across, all.end));
    if (travel_ < 0)
        add(all.first, std::max(above, all.first));
    else
        add(std::min(seen.end + across, all.end), all.end);
    return urls;
}

void Window::fetch(WindowSource &source)
{
    const std::size_t hint = source.size_hint();
    unknown_ = hint == kUnknownSize;
    if (!unknown_)
        set_count(hint);
    else if (count_ < page())
        set_count(page()); // the first page, as skeletons

    const Range range = wanted();
    const bool moved = range.first != read_.first || range.end != read_.end;
    if (moved || stale_)
    {
        read_ = range;
        rows_read_.assign(range.end - range.first, RowView{});
        loaded_.assign(range.end - range.first, false);
        if (range.end > range.first)
            source.want(range.first, range.end - range.first);
    }
    stale_ = false;
    std::size_t last_loaded = 0;
    for (std::size_t i = range.first; i < range.end; ++i)
    {
        const std::size_t at = i - range.first;
        if (!loaded_[at])
            loaded_[at] = source.row(i, &rows_read_[at]);
        if (loaded_[at])
            last_loaded = i + 1;
    }
    // A paged source of unknown size: one page of skeletons past the last row that came in.
    if (unknown_ && last_loaded + page() > count_)
        set_count(last_loaded + page());
}

const RowView *Window::row(std::size_t index) const
{
    if (index < read_.first || index >= read_.end)
        return nullptr;
    const std::size_t at = index - read_.first;
    return at < loaded_.size() && loaded_[at] ? &rows_read_[at] : nullptr;
}

// ---- Pager -------------------------------------------------------------------------------------

int Pager::turn(const InputFrame &input, bool *repeat)
{
    if (repeat != nullptr)
        *repeat = false;
    handled_ = true;
    const int pressed = input.is_pressed(Action::jump_next)   ? 1
                        : input.is_pressed(Action::jump_prev) ? -1
                                                              : 0;
    if (pressed != 0)
    {
        dir_ = pressed;
        hold_ = 0.0f;
        due_ = 0.40f;
        return pressed;
    }
    const int held = input.is_held(Action::jump_next)   ? 1
                     : input.is_held(Action::jump_prev) ? -1
                                                        : 0;
    if (held == 0 || held != dir_)
    {
        dir_ = 0;
        return 0;
    }
    if (hold_ < due_)
        return 0;
    due_ += hold_ >= 1.6f ? 0.07f : 0.12f;
    if (repeat != nullptr)
        *repeat = true;
    return held * (hold_ >= 7.0f ? 8 : hold_ >= 5.0f ? 4 : hold_ >= 3.0f ? 2 : 1);
}

void Pager::update(float dt)
{
    if (!handled_)
        dir_ = 0;
    handled_ = false;
    if (dir_ != 0)
        hold_ += dt;
}

// ---- List --------------------------------------------------------------------------------------

List::List()
{
    style.fill = tone::panel;
    style.fill_focused = kWhite.with_alpha(0.16f);
    style.text = tone::muted;
    style.text_focused = tone::cream;
}

Rect List::row_rect(std::size_t index) const
{
    const float pitch = style.row_h + style.gap;
    const float slot = static_cast<float>(index) - static_cast<float>(window.top());
    return {style.bounds.x, style.bounds.y + slot * pitch, style.bounds.w, style.row_h};
}

ListEvent List::handle(const InputFrame &input)
{
    exit_ = Direction::none;
    paged_ = 0;
    page_held_ = false;
    const std::size_t count = window.count();
    const std::size_t focus = window.focus();
    const auto leave = [&](Direction direction, bool allowed)
    {
        if (!allowed)
            return ListEvent::refused;
        exit_ = direction;
        return ListEvent::exit;
    };
    bool repeat = false;
    if (const int pages = pager_.turn(input, &repeat); pages != 0 && count > 0)
    {
        const auto step = static_cast<long long>(window.page()) * pages;
        const auto target = static_cast<std::size_t>(std::clamp<long long>(
            static_cast<long long>(focus) + step, 0, static_cast<long long>(count) - 1));
        if (target == focus)
        {
            pager_.stop();
            return repeat ? ListEvent::ended : ListEvent::refused;
        }
        window.set_focus(target);
        paged_ = pages;
        page_held_ = repeat;
        return ListEvent::moved;
    }
    switch (input.nav)
    {
    case Direction::up:
        if (focus == 0 || count == 0)
            return input.nav_repeat ? ListEvent::none : leave(Direction::up, style.exit_up);
        window.set_focus(focus - 1);
        return ListEvent::moved;
    case Direction::down:
        if (focus + 1 >= count)
            return input.nav_repeat ? ListEvent::none : ListEvent::refused;
        window.set_focus(focus + 1);
        return ListEvent::moved;
    case Direction::left:
        return input.nav_repeat ? ListEvent::none : leave(Direction::left, style.exit_left);
    case Direction::right:
        return input.nav_repeat ? ListEvent::none : leave(Direction::right, style.exit_right);
    default:
        break;
    }
    if (input.is_pressed(Action::confirm) && count > 0 && window.row(focus) != nullptr)
        return ListEvent::activated;
    return ListEvent::none;
}

void List::update(float dt, bool reduce_motion, WindowSource &source)
{
    pager_.update(dt);
    window.fetch(source);
    const RowView *focused = window.row(window.focus());
    marquee_.focus(focused != nullptr ? std::string_view(focused->key) : std::string_view());
    marquee_.update(dt, reduce_motion);
}

void List::draw(gfx::DrawList &list, const ui::Fonts &fonts, bool focused, float pop) const
{
    const Window::Range range = window.visible();
    for (std::size_t i = range.first; i < range.end; ++i)
    {
        const Rect r = row_rect(i);
        const bool here = i == window.focus();
        if (here && focused)
            draw_focus(list, r, style.radius, FocusKind::stacked, pop);
        list.rounded_rect(r, style.radius, here ? style.fill_focused : style.fill);
        const RowView *view = window.row(i);
        if (view == nullptr)
        {
            // Not in yet: the row's shape, and a bar where its words go.
            list.rounded_rect({r.x + style.text_pad, r.cy() - 9.0f, r.w * 0.45f, 18.0f}, 9.0f,
                              tone::skeleton_block);
            continue;
        }
        const Marquee *marquee = here ? &marquee_ : nullptr;
        if (text)
        {
            text(list, r, *view, i, marquee);
            continue;
        }
        const float size = style.text_size;
        const float width = r.w - 2.0f * style.text_pad;
        const bool two = marquee != nullptr && marquee->still() &&
                         fonts.semibold.measure(view->text, size) > width;
        const float line = size * 1.2f;
        const float baseline = baseline_for(r.cy() - (two ? line * 0.5f : 0.0f), size);
        draw_long_text(list, fonts.semibold, view->text, r.x + style.text_pad, baseline, size,
                       width, here ? style.text_focused : style.text, marquee, line);
    }
}

} // namespace ptv::widgets
