// ProsperoTV - Movies, nested provider categories, shows and seasons.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tv/shared.hpp"
#include "tv/widgets/grid.hpp"
#include "tv/widgets/letter_jump.hpp"
#include "tv/widgets/list.hpp"
#include "ui/glyphs.hpp"
namespace ptv
{
class VodScreen
{
  public:
    explicit VodScreen(Shared &shared);
    void enter();
    // dt: the frame's seconds, for a held L2 or R2 and the marquee.
    void update(float dt = 0.0f);
    void handle(const InputFrame &, ui::Feedback &);
    bool back();
    void refresh();
    void draw(ui::Canvas &) const;
    std::vector<ArtWant> image_urls() const;
    int hints(ui::Hint *, int) const;
    bool details_open() const
    {
        return details_open_;
    }
    bool filters_open() const
    {
        return filters_open_;
    }
    bool at_top() const
    {
        return !details_open_ && !filters_open_ && !letters_.is_open() &&
               shared_.model.view.vod_focus < columns();
    }
    bool on_letters() const
    {
        return letters_.is_open();
    }
    // The A-Z rail: shown while the list is in title order.
    bool rail_shown() const
    {
        return has_letters();
    }
    // The letter the open letter jump has in focus.
    int letter_focus() const
    {
        return letters_.focus();
    }
    // Where the poster grid's first cell is on screen: how far it is scrolled, gliding or not.
    float grid_top() const
    {
        return grid_.cell_rect(0).y;
    }
    unsigned result_count() const;
    std::vector<std::string> result_titles() const;   // in the order they are listed
    std::vector<std::string> category_titles() const; // as shown

  private:
    enum class Kind
    {
        movies,
        shows,
        all,
        category,
        item,
        resume // carry on with a show, at the top of its episode list
    };
    struct Row
    {
        Kind kind;
        std::string text, category;
        unsigned item = 0;
        std::optional<unsigned> count = std::nullopt;
        std::string key{};
    };
    // The rows as the grid and the list read them: only their window.
    struct Rows final : widgets::WindowSource
    {
        explicit Rows(const VodScreen &the_screen) : screen(the_screen)
        {
        }
        std::size_t size_hint() const override
        {
            return screen.rows_.size();
        }
        bool row(std::size_t index, widgets::RowView *out) override;
        void want(std::size_t, std::size_t) override
        {
        }
        const VodScreen &screen;
    };
    // Where a row's picture comes from, or "".
    std::string art_of(const Row &row) const;
    void draw_poster(ui::Canvas &canvas, const Row &row, const Rect &box, float ring) const;
    // The grid or the list follow view.vod_focus, and it follows them back. A snap puts the
    // focused row `offset` rows down the view (-1: the screen's usual place).
    void follow_focus(bool snap, int offset = -1);
    void sync();
    int columns() const;
    // Movies or series listed by title: the title sort, or a recently-added list without dates.
    bool title_order() const;
    // The rail: a list in title order with letters to show.
    bool has_letters() const;
    // The letter jump opens under any sort; another sort turns to title order while it is open.
    bool letters_worth_opening() const;
    std::array<bool, kLetterCount> leads() const;
    // The focused row's letter, or -1 ("Browse all" and other rows without one).
    int current_letter() const;
    // '#' at the end of the rail: the list sorts it after the letters.
    bool hash_last() const;
    void enter_letters();
    void jump_to(int letter);
    // The sort and the place the letter jump left, when it closes without a jump.
    void restore_order();
    void handle_input(const InputFrame &, ui::Feedback &);
    // FocusMemory: each level, filter and search keeps its own place, by a row's identity.
    std::string memory_row() const;
    std::string identity(const Row &row) const;
    int find_identity(std::string_view id) const;
    int view_offset() const;
    void remember_focus();
    void draw_letters(ui::Canvas &) const;
    void draw_details(ui::Canvas &) const;
    void draw_filters(ui::Canvas &) const;
    void handle_filters(const InputFrame &);
    // A row that stands for one movie or episode, with its artwork beside it.
    static bool shows_a_title(const Row &row);
    const Row *focused() const;
    // Cross starts the video, rather than opening a list.
    bool focused_plays() const;
    Shared &shared_;
    std::vector<Row> rows_;
    std::string category_text_; // view.vod_category, to show
    unsigned revision_ = ~0u, model_revision_ = ~0u, counts_revision_ = ~0u;
    Rows source_{*this};
    widgets::Grid grid_; // movies and series: posters
    widgets::List list_; // a series' episodes
    widgets::LetterJump letters_;
    std::array<int, kLetterCount> letter_starts_{};
    std::array<bool, kLetterCount> letter_leads_{}; // in any order
    bool undated_ = false;                          // no title has a date added
    // The sort the letter jump turned from (-1: none), and the title and its place on screen.
    int letters_sort_ = -1;
    std::string letters_item_;
    int letters_offset_ = 0;
    // What the last sync() saw: the list's memory row, its search, and the focused row.
    std::string synced_row_, synced_query_, synced_item_;
    FocusSpot remembered_; // what remember_focus() last wrote
    bool details_open_ = false, filters_open_ = false;
    int filter_focus_ = 0;
    float detail_scroll_ = 0;
    std::string detail_item_id_;
};
} // namespace ptv
