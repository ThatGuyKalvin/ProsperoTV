// ProsperoTV - A windowed grid: the kit's gliding grid over a WindowSource; no wrap, L2/R2 page.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/widgets/list.hpp"
#include "ui/components/grid.hpp"

#include <functional>
#include <string>
#include <vector>

namespace ptv::widgets
{

class Grid
{
  public:
    // Draws one cell: `row` is null while it is not loaded (a skeleton). focus is 0..1.
    using Cell = std::function<void(ui::Canvas &canvas, const Rect &cell, std::size_t index,
                                    const RowView *row, float focus)>;

    Grid();
    ui::GridStyle &style()
    {
        return view_.style;
    }
    // Columns from the style; `rows_in_view` whole rows make one page.
    void set_shape(int columns, int rows_in_view);
    void set_bounds(const Rect &bounds)
    {
        view_.set_bounds(bounds);
    }
    const Rect &bounds() const
    {
        return view_.bounds();
    }
    Cell cell;

    // Reads the window from the source: the count, the rows in view and the page ahead.
    void fetch(WindowSource &source);
    // The data changed under the same indices: read them again at the next fetch().
    void invalidate()
    {
        window_.invalidate();
    }
    std::size_t count() const
    {
        return window_.count();
    }
    int focus() const
    {
        return view_.focus();
    }
    void set_focus(std::size_t index, bool snap = true);
    // Focus on index, its row `offset` rows below the top of the view.
    void place(std::size_t index, int offset);
    // Rows between the top of the view and the focused one.
    int view_offset() const;
    const RowView *row(std::size_t index) const
    {
        return window_.row(index);
    }
    const Window &window() const
    {
        return window_;
    }
    // Art in the window's order (Window::art): nothing outside it.
    std::vector<std::string> art() const
    {
        return window_.art();
    }

    // Moves, Cross, and L2/R2. No edge wraps; an edge that is not an exit refuses. A page
    // turned sounds the tab cue; a page pressed at the end refuses, a held one bumps.
    ui::Event handle(const InputFrame &input, ui::Feedback &feedback);
    Direction exit() const
    {
        return view_.exit();
    }
    // Pages the last handle() turned (+ towards the end), and whether they were a hold's.
    int paged() const
    {
        return paged_;
    }
    bool page_held() const
    {
        return page_held_;
    }
    void set_active(bool active)
    {
        view_.set_active(active);
    }
    void enter()
    {
        view_.enter();
    }
    Rect cell_rect(int index) const
    {
        return view_.cell_rect(index);
    }
    // Reduce motion settles the kit's glide and fade at once; a hold still keeps real time.
    void update(float dt, bool reduce_motion);
    void draw(ui::Canvas &canvas) const
    {
        view_.draw(canvas);
    }

  private:
    void follow();
    // The rows the kit's scroll shows right now, gliding or not.
    Window::Range shown() const;
    ui::GridView view_;
    Window window_;
    Pager pager_;
    int paged_ = 0;
    bool page_held_ = false;
};

} // namespace ptv::widgets
