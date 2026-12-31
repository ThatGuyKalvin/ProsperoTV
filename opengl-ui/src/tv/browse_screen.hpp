// ProsperoTV - Live TV and Favorites: the channel in focus as a hero, the list as a grid.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/shared.hpp"
#include "tv/widgets/chips.hpp"
#include "tv/widgets/grid.hpp"
#include "tv/widgets/letter_jump.hpp"
#include "ui/components/stat.hpp"
#include "ui/components/tabs.hpp"
#include "ui/glyphs.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace ptv
{

class BrowseScreen
{
  public:
    enum class Result
    {
        none,
        play,     // a channel was queued in the model
        selected, // a channel was chosen for multiview; no foreground playback
        search,   // open the search sheet
        sources,  // there is no source yet: go and add one
    };

    explicit BrowseScreen(Shared &shared);

    // Which list the screen shows from now on (the whole catalog by groups,
    // or the favorites), with the focus back on the channel it was on.
    void show(bool favorites);
    // Replays the entrance.
    void enter();

    // Everything but Back, which the app shares out through back().
    Result handle(const InputFrame &input, ui::Feedback &feedback);
    // One step back inside the screen. False when there is nowhere to go.
    bool back(ui::Feedback &feedback);
    // Up here goes to the tab bar.
    bool at_top() const;
    // False when nothing on the screen can hold the focus (Favorites empty with no search).
    bool takes_focus() const;
    std::string search_key() const;
    // What narrows the list, as the heading writes it after SEARCH.
    std::string search_summary() const;
    void update(float dt);
    void draw(ui::Canvas &canvas) const;
    int hints(ui::Hint *out, int capacity) const;

    // The channel in focus, or null: the backdrop takes its colours.
    // The channel in focus, to read and let go: nothing when the list is empty.
    std::optional<iptv::ChannelView> focused() const;
    std::vector<ArtWant> image_urls() const;
    bool showing_favorites() const
    {
        return favorites_;
    }
    void set_selection_mode(bool value)
    {
        selection_mode_ = value;
    }
    // The letter jump is open over the list.
    bool on_letters() const
    {
        return letters_.is_open();
    }

  private:
    enum class Zone
    {
        grid,
        groups,
    };
    // The visible channels, as the grid reads them: only its window.
    struct Channels final : widgets::WindowSource
    {
        explicit Channels(const Model &the_model) : model(the_model)
        {
        }
        std::size_t size_hint() const override;
        bool row(std::size_t index, widgets::RowView *out) override;
        void want(std::size_t, std::size_t) override
        {
        }
        const Model &model;
    };

    unsigned focused_index() const;
    int current_letter() const;
    int count() const
    {
        return static_cast<int>(grid_.count());
    }
    // Which letters have channels under them, and whether the jump is worth opening.
    std::array<bool, kLetterCount> leads() const;
    bool letters_worth_opening() const;
    // '#' at the end of the rail: the list sorts it after the letters.
    bool hash_last() const;
    float rail_y(int letter) const;
    // The focus moved in handle(): what the next update() keeps when the list changes.
    void note_focus();
    // The focus went from `before` to where it is: the hero follows, with its
    // hand-over or (in a run of steps) at once.
    void show_focus(int before, bool animate);
    void draw_rail(ui::Canvas &canvas) const;
    void apply_group(const std::string &chip);
    void restart_list();
    void begin_swap(int from);
    float appear(int order) const;
    void draw_hero_text(ui::Canvas &canvas, const iptv::ChannelView &channel, unsigned index,
                        bool favorite, float alpha, float dx) const;
    void draw_hero_art(ui::Canvas &canvas, const iptv::ChannelView &channel, float alpha) const;
    void draw_list_header(ui::Canvas &canvas) const;
    void draw_waiting(ui::Canvas &canvas) const;
    // FocusMemory (in UiSession): the screen and row the focus is kept under.
    const char *memory_screen() const;
    std::string memory_row() const;
    void remember_focus();
    // The remembered place in the current row, if any. False when there is none.
    bool restore_focus();
    Shared &shared_;
    Channels channels_;
    widgets::Grid grid_;
    widgets::LetterJump letters_;
    // Live TV's search was on: when it ends, the list opens where it was before it.
    bool was_narrowed_ = false;
    // A search that matched nothing put the focus on the chips: back to the list once it fills.
    bool emptied_by_search_ = false;
    // The focused name's scroll, on its tile and in the hero.
    widgets::Marquee marquee_;
    widgets::Chips groups_;
    unsigned chips_revision_ = ~0u, chips_lists_revision_ = ~0u;
    // The chips after All and Recent: the provider's own top categories when
    // the source has any, otherwise News, Sports and Kids.
    std::vector<std::string> chip_categories_;
    void rebuild_chips();
    std::string current_chip() const;
    static std::string group_key(Group group);
    ui::EmptyState empty_; // kids-only mode with nothing approved
    bool kids_only_ = false;
    InlineState inline_; // what stands in for an empty list
    widgets::ProgressHold hold_;
    ListState list_state();
    bool inline_button() const;
    // The empty state's button, or Cancel on the bar: true when Cross did something.
    bool act_inline(ui::Feedback &feedback, Result *result);
    void draw_inline(ui::Canvas &canvas) const;
    bool favorites_ = false;
    bool selection_mode_ = false;
    Zone zone_ = Zone::grid;
    unsigned seen_revision_ = 0;
    // The search the list was last narrowed by: a new one opens at its first result.
    std::string seen_search_;
    bool keep_place_ = false; // the list is about to lose the focused channel: stay put
    std::string focused_id_;
    FocusSpot remembered_; // what remember_focus() last wrote, row included
    float age_ = 10.0f;
    // The hero changes hands when the focus moves: the channel that leaves
    // and how far along the hand-over is.
    iptv::Channel previous_;
    unsigned previous_index_ = 0;
    bool previous_favorite_ = false;
    bool has_previous_ = false;
    float travel_ = 1.0f;
    tween::Timer swap_;
    ui::Pulse star_;
    // The plate under the letter of the channel in focus glides along the rail.
    tween::Spring rail_y_;
    tween::Spring rail_focus_;
};

} // namespace ptv
