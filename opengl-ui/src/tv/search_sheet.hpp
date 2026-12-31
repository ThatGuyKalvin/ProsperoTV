// ProsperoTV - Search and filter: a drawer over the channel list it narrows.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/shared.hpp"
#include "tv/widgets/chips.hpp"
#include "tv/widgets/keyboard.hpp"
#include "ui/components/search_field.hpp"
#include "ui/components/select.hpp"
#include "ui/components/sheet.hpp"
#include "ui/components/tabs.hpp"
#include "ui/glyphs.hpp"

#include <cstdint>

namespace ptv
{
// A result's second line: source, detail and, for a programme, its start.
std::string search_result_line(const Model::SearchResult &result);

// What a result is, as the type chips name it: Live TV holds channels and programs.
enum class SearchType : std::uint8_t
{
    all,
    live,
    movies,
    series,
};

// The list behind the drawer answers every change at once, so there is
// nothing to apply: closing it only puts the drawer away.
class SearchSheet
{
  public:
    // The on-screen keyboard is the App's (else its own): Cross on the field opens it.
    SearchSheet(Shared &shared, widgets::Keyboard &keyboard);
    explicit SearchSheet(Shared &shared) : SearchSheet(shared, own_keyboard_)
    {
    }

    // Starts on the type it was opened from.
    void open(ui::Feedback &feedback, SearchType type = SearchType::all);
    // Without a sound or an exit (the menu is closing).
    void dismiss();
    bool is_open() const
    {
        return sheet_.is_open();
    }

    // While open it takes every input.
    void handle(const InputFrame &input, ui::Feedback &feedback);
    void update(float dt);
    void draw(ui::Canvas &canvas) const;
    void hints(widgets::HintBar &bar) const;
    std::optional<Model::SearchResult> take_navigation();
    // Tests: the chips, and the results the chosen ones show.
    const widgets::Chips &types() const
    {
        return types_;
    }
    const widgets::Chips &sources() const
    {
        return sources_;
    }
    bool on_sources() const
    {
        return zone_ == Zone::sources;
    }
    bool on_types() const
    {
        return zone_ == Zone::types;
    }
    bool on_results() const
    {
        return zone_ == Zone::results;
    }
    bool on_field() const
    {
        return zone_ == Zone::field;
    }
    // The keyboard is open and has the focus.
    bool on_keys() const
    {
        return zone_ == Zone::keys && keyboard_.is_open();
    }
    std::vector<Model::SearchResult> shown_results() const;
    // The pictures of the results in view, the focused one first.
    std::vector<ArtWant> image_urls() const;
    std::optional<Model::SearchResult> focused_result() const
    {
        if (zone_ != Zone::results || shown_.empty())
            return std::nullopt;
        return results_[shown_[static_cast<std::size_t>(result_focus_)]];
    }
    bool truncated() const
    {
        return truncated_;
    }
    // What the empty list says: the prompt for its type, or where the matches are.
    std::string empty_text() const;

  private:
    enum class Zone
    {
        field,
        keys, // the on-screen keyboard, under the field
        results,
        types,   // the type chips above the results
        sources, // the source chips under them
        country,
        category,
        language,
        quality,
        show,
        reset,
    };

    bool usable(Zone zone) const;
    void go(Zone zone, ui::Feedback &feedback);
    void step(int direction, ui::Feedback &feedback);
    // The dropdowns and the field as the model has them.
    void sync();
    void sync_results();
    void refilter(const std::optional<Model::SearchResult> &focused);
    void chosen(ui::Feedback &feedback);
    // The chips from the results: types disable when empty, a source shows once it has some.
    void sync_chips();
    bool shows(const Model::SearchResult &result) const;
    float results_top() const;
    int rows() const;
    void draw_results(ui::Canvas &canvas) const;
    void reset(ui::Feedback &feedback);
    Rect area() const;
    ui::Select &select_of(Zone zone);
    void draw_content(ui::Canvas &canvas, float opacity) const;
    void handle_keys(const InputFrame &input, ui::Feedback &feedback);
    Rect keys_area() const;
    void draw_unlisted(ui::Canvas &canvas, const Rect &row, const char *label) const;

    std::vector<Model::SearchResult> results_;
    std::vector<unsigned> shown_; // results_ under the chosen chips
    widgets::Chips types_, sources_;
    std::optional<Model::SearchResult> navigation_;
    std::string results_query_;
    unsigned results_revision_ = ~0u, local_revision_ = ~0u, discovery_revision_ = ~0u;
    unsigned discovery_generation_ = ~0u;
    std::size_t discovery_next_ = 0;  // the other sources' matches held so far
    unsigned kind_counts_[4]{};       // results held of each kind, up to the limit
    int result_focus_ = 0, result_top_ = 0;
    bool truncated_ = false;
    Shared &shared_;
    widgets::Keyboard own_keyboard_;
    widgets::Keyboard &keyboard_;
    ui::Sheet sheet_;
    ui::SearchField field_;
    ui::Select country_;
    ui::Select category_;
    ui::Select language_;
    ui::TabBar quality_;
    Zone zone_ = Zone::field;
    bool asked_more_ = false;  // More characters asked the system keyboard
    std::string query_before_; // the query then: a new one means it answered
    unsigned seen_revision_ = 0;
    tween::Spring show_focus_;
    tween::Spring reset_focus_;
    ui::Pulse press_;
    tween::Spring count_; // the number of matches, counting toward the new total
};

} // namespace ptv
