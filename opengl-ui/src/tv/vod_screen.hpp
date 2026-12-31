// ProsperoTV - Movies, nested provider categories, shows and seasons.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tv/shared.hpp"
#include "tv/widgets/art_view.hpp"
#include "tv/widgets/grid.hpp"
#include "tv/widgets/letter_jump.hpp"
#include "tv/widgets/list.hpp"
#include "tv/widgets/version_menu.hpp"
#include "ui/glyphs.hpp"

#include <tuple>
#include <unordered_map>
#include <utility>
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
    const InlineState &inline_state() const
    {
        return inline_;
    }
    int hints(ui::Hint *, int) const;
    // The empty state's Add source or Go to Sources was pressed: taken once.
    bool take_wants_sources()
    {
        return std::exchange(wants_sources_, false);
    }
    bool details_open() const
    {
        return details_open_;
    }
    // The Version menu is open: it has the controller, Options and Back included.
    bool versions_open() const
    {
        return versions_.is_open();
    }
    // Tests: the Version menu as drawn.
    const widgets::Sheet &versions() const
    {
        return versions_;
    }
    // Options on a movie's page with several versions opens the Version menu.
    bool takes_options() const
    {
        return details_open_ && versions_list_.size() > 1;
    }
    // The movie the page shows: its own, or the version chosen.
    std::optional<unsigned> detail_item() const;
    // The sheet over the screen, with the other layers.
    void draw_layers(ui::Canvas &canvas) const;
    // Something to focus: the overview with no source has its button, one with none has not;
    // a wait has none until its Cancel (the tab bar holds the focus meanwhile, as in Live TV).
    bool takes_focus() const
    {
        using Show = InlineState::Show;
        if (standing_in() && inline_.show == Show::empty)
            return inline_.empty.action != widgets::EmptyAction::none;
        if (!standing_in() && (!rows_.empty() || shared_.model.view.vod_kind < 0))
            return true;
        if (inline_.show == Show::nothing || inline_.show == Show::skeleton)
            return false;
        return inline_.show != Show::progress || !inline_.progress.cancel.empty();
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
    // Where a row's picture comes from: its key in the art service and its candidates. An
    // episode's is its own picture, then its series' poster; none: grp "".
    struct ArtRef
    {
        std::string grp;
        bool episode = false, has_own = false;
    };
    // Worked out once per row per frame.
    const ArtRef &art_ref(const Row &row) const;
    // The row's picture as its tile shows it, in every state (title: the words missing art
    // writes, as the face writes them).
    widgets::ArtView poster_art(const Row &row, std::string_view title, bool focused) const;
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
    // What stands in for an empty list, and what its button does.
    ListState list_state();
    InlineState overview_state() const;
    widgets::InlineMessage list_note() const;
    // A playlist's on-demand titles come with its channel list, which is on its way.
    bool channels_coming() const
    {
        const Model &model = shared_.model;
        return model.active_source() == iptv::SourceKind::Custom && !model.has_catalog() &&
               model.channels_started_ms().has_value();
    }
    // The source's list was cancelled or failed before it came: it is not refreshed, not empty.
    bool list_never_came() const
    {
        const Model &model = shared_.model;
        return model.active_source() == iptv::SourceKind::Custom && !model.has_catalog() &&
               !model.refreshing() && !model.source_empty() &&
               !model.vod().loaded() && (model.channels_cancelled() || model.catalog_failed());
    }
    // The overview's cards give way to an inline state.
    bool standing_in() const
    {
        return shared_.model.view.vod_kind < 0 && inline_.show != InlineState::Show::list;
    }
    bool act_inline(ui::Feedback &feedback);
    void draw_inline(ui::Canvas &canvas) const;
    InlineState inline_;
    widgets::InlineMessage note_; // a fact about the list shown, in the old status line's place
    widgets::ProgressHold hold_;
    bool wants_sources_ = false;
    Shared &shared_;
    std::vector<Row> rows_;
    std::string category_text_; // view.vod_category, to show
    // What took titles out of the list: parental rules, or categories the viewer hid.
    bool parental_out_ = false, hidden_out_ = false;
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
    // Versions (3j): the movie's copies under the same title, until 4i groups them by TMDB id.
    // The page's versions again when the library or the Model changed: the copies of its title
    // the grid would show. False when the cached list still holds.
    bool refresh_versions();
    std::vector<widgets::VersionItem> version_rows() const;
    std::vector<widgets::MenuItem> version_menu_items() const;
    void open_versions(ui::Feedback &feedback);
    std::vector<unsigned> versions_list_; // catalog indexes, in list order
    std::optional<unsigned> detail_choice_;
    std::string detail_choice_id_; // the chosen version's id: its index may move
    // What versions_list_ was found for: the library's and the Model's revisions, the title.
    std::tuple<unsigned, unsigned, std::string> versions_key_{};
    std::vector<std::string> versions_ids_; // their catalog ids, the same order
    std::optional<unsigned> page_item_;     // the page's title, found by detail_item_id_
    mutable std::string version_source_;    // the source's name the items borrow
    widgets::Sheet versions_;
    struct ArtRefs
    {
        float clock = -1.0f;
        unsigned revision = 0;
        int kind = -1;
        std::string cover;
        std::unordered_map<unsigned, ArtRef> rows;
    };
    mutable ArtRefs art_refs_;
};
} // namespace ptv
