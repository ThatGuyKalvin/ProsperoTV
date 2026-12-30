// ProsperoTV - Windowed lists: only the rows in view and one page ahead are read and drawn.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/art_url.hpp"
#include "tv/kit.hpp"
#include "tv/widgets/marquee.hpp"

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace ptv::widgets
{

// What one row shows, filled only for rows in the window.
struct RowView
{
    std::string key;    // a stable id: focus memory and the marquee follow it
    std::string text;   // the title
    std::string detail; // a second, muted line, or nothing
    std::string art;    // the picture's address, or nothing
};

inline constexpr std::size_t kUnknownSize = static_cast<std::size_t>(-1);

// Where a list's rows come from. A paged source (L4) answers row() false until its page is in.
struct ArtAsk
{
    std::string url;
    ArtPriority priority;
};

struct WindowSource
{
    virtual ~WindowSource() = default;
    // kUnknownSize while a paged source does not know yet. A paged source says it has ended by
    // answering a known size from then on.
    virtual std::size_t size_hint() const = 0;
    // False: not loaded, the row draws a skeleton.
    virtual bool row(std::size_t index, RowView *out) = 0;
    // The rows the list will want next.
    virtual void want(std::size_t first, std::size_t count) = 0;
};

// The rows in view, the focus, and the page ahead on the side the focus travels.
class Window
{
  public:
    struct Range
    {
        std::size_t first = 0, end = 0;
    };

    void set_shape(int columns, int rows_in_view);
    int columns() const
    {
        return columns_;
    }
    int rows_in_view() const
    {
        return rows_;
    }
    std::size_t page() const
    {
        return static_cast<std::size_t>(columns_) * static_cast<std::size_t>(rows_);
    }
    // Set by fetch() from the source's size_hint(); an unknown size grows as rows load.
    void set_count(std::size_t count);
    std::size_t count() const
    {
        return count_;
    }
    std::size_t focus() const
    {
        return focus_;
    }
    // The first index of the top row in view.
    std::size_t top() const
    {
        return top_;
    }
    // Moves the focus, scrolling by whole rows as little as brings it into view.
    void set_focus(std::size_t index);
    // The same, with the focus's row `offset` rows below the top of the view.
    void place(std::size_t index, int offset);
    // Scrolls so that `first_row_index` is the first index in view, as far as the end allows.
    void set_top(std::size_t index);
    // +1 towards the end, -1 towards the start, 0 before any move.
    int travel() const
    {
        return travel_;
    }
    Range visible() const;
    // What a glide still shows on its way (the grid's scroll); united into wanted().
    void set_shown(Range shown)
    {
        shown_ = shown;
    }
    // visible() plus one page on the side of travel, the row on each side that a scroll
    // still shows as it glides away, and what set_shown() named.
    Range wanted() const;
    // The wanted rows' art, in the order to fetch it: the focus, the rows in view (and those a
    // glide shows), the row each side, then the page ahead. Each address once, at the
    // priority of where it first comes: focused, visible (a glide's too), then prefetch.
    std::vector<ArtAsk> art() const;

    // Reads the wanted rows (again after invalidate() or once they move) and asks for the next
    // page. Rows that were not loaded are asked again each time.
    void fetch(WindowSource &source);
    void invalidate()
    {
        stale_ = true;
    }
    // A row read by fetch(), or null: outside the window or not loaded.
    const RowView *row(std::size_t index) const;

  private:
    void clamp_top();
    int columns_ = 1, rows_ = 1;
    std::size_t count_ = 0, focus_ = 0, top_ = 0;
    int travel_ = 0;
    bool stale_ = true;
    bool unknown_ = false;
    Range read_, shown_;
    std::vector<RowView> rows_read_;
    std::vector<bool> loaded_;
};

// L2 and R2: a press turns one page; held, after 0.4 s every 0.12 s, after 1.6 s every 0.07 s,
// then two, four and eight pages a turn after 3, 5 and 7 s.
class Pager
{
  public:
    // Pages this frame: + towards the end. `repeat`: a step of a hold, not a press.
    int turn(const InputFrame &input, bool *repeat = nullptr);
    // Once a frame. A frame without turn() (something else had the controller) ends a hold.
    void update(float dt);
    // The end of the list ends a hold.
    void stop()
    {
        dir_ = 0;
    }

  private:
    int dir_ = 0;
    float hold_ = 0.0f, due_ = 0.0f;
    bool handled_ = false;
};

enum class ListEvent : std::uint8_t
{
    none,
    moved,
    activated,
    refused, // an edge that is not an exit, or a page pressed at the end
    ended,   // a held page reached the end: a short bump
    exit,    // see exit()
};

struct ListStyle
{
    Rect bounds{kMargin, 288.0f, 1110.0f, 590.0f};
    float row_h = 75.0f;
    float gap = 10.0f;
    float radius = 12.0f;
    float text_size = 25.0f;
    float text_pad = 24.0f;
    Color fill;
    Color fill_focused;
    Color text;
    Color text_focused;
    bool exit_up = true, exit_left = true, exit_right = true;
};

// A column of text rows, windowed. Only a layer consumes Back, so this never does.
class List
{
  public:
    // Draws a row's text; the default writes RowView::text with draw_long_text.
    using Text = std::function<void(gfx::DrawList &list, const Rect &row, const RowView &view,
                                    std::size_t index, const Marquee *marquee)>;

    ListStyle style;
    Text text;
    Window window;

    List();
    ListEvent handle(const InputFrame &input);
    Direction exit() const
    {
        return exit_;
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
    // Once a frame: reads the window from the source and runs the marquee.
    void update(float dt, bool reduce_motion, WindowSource &source);
    void draw(gfx::DrawList &list, const ui::Fonts &fonts, bool focused, float pop) const;
    Rect row_rect(std::size_t index) const;

  private:
    Pager pager_;
    Marquee marquee_;
    Direction exit_ = Direction::none;
    int paged_ = 0;
    bool page_held_ = false;
};

} // namespace ptv::widgets
