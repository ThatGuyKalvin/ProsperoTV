// ProsperoTV - A windowed grid.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/grid.hpp"

#include <algorithm>
#include <cmath>

namespace ptv::widgets
{

Grid::Grid()
{
    view_.style.wrap = ui::GridWrap::none; // grids and long lists never wrap
    view_.set_count(0);
    view_.content =
        [this](ui::Canvas &canvas, const Rect &r, const ui::CardItem &, int index, float focus)
    {
        if (cell && index >= 0)
            cell(canvas, r, static_cast<std::size_t>(index),
                 window_.row(static_cast<std::size_t>(index)), focus);
    };
}

void Grid::set_shape(int columns, int rows_in_view)
{
    view_.style.columns = columns;
    window_.set_shape(columns, rows_in_view);
}

void Grid::follow()
{
    window_.set_focus(static_cast<std::size_t>(std::max(view_.focus(), 0)));
}

Window::Range Grid::shown() const
{
    const ui::GridStyle &style = view_.style;
    if (style.padding < 0.0f || style.cell_height <= 0.0f || window_.count() == 0)
        return {};
    const float pitch = style.cell_height + style.gap_y;
    const float scrolled = view_.bounds().y + style.padding - view_.cell_rect(0).y;
    const float top = std::max(scrolled / pitch, 0.0f);
    const auto across = static_cast<std::size_t>(window_.columns());
    const auto first = static_cast<std::size_t>(std::floor(top));
    const auto end = static_cast<std::size_t>(
        std::ceil(top + static_cast<float>(window_.rows_in_view()) - 0.001f));
    return {std::min(first * across, window_.count()), std::min(end * across, window_.count())};
}

void Grid::fetch(WindowSource &source)
{
    const std::size_t hint = source.size_hint();
    if (hint != kUnknownSize)
        window_.set_count(hint);
    view_.set_count(static_cast<int>(std::min<std::size_t>(window_.count(), 0x7fffffff)));
    follow();
    // A glide from the page before still shows it: kept until the scroll has left it.
    window_.set_shown(shown());
    window_.fetch(source);
    view_.set_count(static_cast<int>(std::min<std::size_t>(window_.count(), 0x7fffffff)));
}

void Grid::set_focus(std::size_t index, bool snap)
{
    view_.set_focus(static_cast<int>(std::min<std::size_t>(index, 0x7fffffff)), snap);
    follow();
}

void Grid::place(std::size_t index, int offset)
{
    const auto across = static_cast<std::size_t>(std::max(window_.columns(), 1));
    const std::size_t row = index / across;
    const auto above = static_cast<std::size_t>(std::max(offset, 0));
    view_.set_focus_at_top(static_cast<int>((row > above ? row - above : 0) * across));
    view_.set_focus(static_cast<int>(index), true);
    window_.place(static_cast<std::size_t>(std::max(view_.focus(), 0)), offset);
}

int Grid::view_offset() const
{
    const auto across = static_cast<std::size_t>(window_.columns());
    return static_cast<int>(window_.focus() / across - window_.top() / across);
}

ui::Event Grid::handle(const InputFrame &input, ui::Feedback &feedback)
{
    paged_ = 0;
    page_held_ = false;
    bool repeat = false;
    const int turn = pager_.turn(input, &repeat);
    if (turn != 0 && count() > 0)
    {
        const long long focus = view_.focus();
        const long long target = std::clamp(focus + static_cast<long long>(window_.page()) * turn,
                                            0LL, static_cast<long long>(count()) - 1);
        if (target == focus)
        {
            pager_.stop(); // the end of the list ends a hold
            if (repeat)
            {
                feedback.play(audio::Cue::error, 0.8f, 0.0f, 0.3f); // a short bump
                feedback.rumble(0.1f, 0.05f);
            }
            else
                feedback.play(audio::Cue::error, 1.0f, 0.0f, 0.6f);
            return ui::Event::none;
        }
        // A press glides to the next page; a hold flips them.
        view_.set_focus(static_cast<int>(target), repeat);
        follow();
        paged_ = turn;
        page_held_ = repeat;
        feedback.play(audio::Cue::tab, turn > 0 ? 0.96f : 1.04f, 0.0f, repeat ? 0.5f : 1.0f);
        return ui::Event::moved;
    }
    const ui::Event event = view_.handle(input, feedback);
    follow();
    return event;
}

void Grid::update(float dt, bool reduce_motion)
{
    pager_.update(dt);
    view_.style.reduced_motion = reduce_motion;
    view_.update(reduce_motion ? 1.0f : dt);
}

} // namespace ptv::widgets
