// ProsperoTV - Continue watching, favorites and usual channels.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/home_screen.hpp"
#include "tv/widgets/backdrop.hpp"
#include "tv/draw.hpp"
#include "tv/i18n.hpp"
#include "tv/locale_format.hpp"
#include "tv/persisted_text.hpp"
#include "tv/title_text.hpp"
#include "tv/widgets/button.hpp"
#include "tv/widgets/empty_state.hpp"
#include "tv/widgets/focus.hpp"
#include "tv/widgets/load_timer.hpp"
#include "tv/widgets/progress.hpp"
#include <algorithm>
namespace ptv
{
void HomeScreen::update()
{
    // A star given in Live TV changes no visible list, only the favorites: Home follows both.
    if (revision_ == shared_.model.revision() && lists_revision_ == shared_.model.lists_revision())
        return;
    const bool first = revision_ == ~0u;
    revision_ = shared_.model.revision();
    lists_revision_ = shared_.model.lists_revision();
    std::array<std::string, 3> selected;
    for (unsigned i = 0; i < rows_.size(); ++i)
        if (!rows_[i].empty())
            selected[i] = rows_[i][focus_[i]].id;
    // A new App (after playback) opens on the column and items the memory kept.
    const FocusMemory &memory = shared_.session.focus;
    if (first)
    {
        if (const FocusSpot *here = memory.find("home", memory_row("column")))
            column_ = std::clamp(here->index, 0, 2);
        for (unsigned i = 0; i < rows_.size(); ++i)
            if (const FocusSpot *spot = memory.find("home", memory_row(std::to_string(i))))
            {
                selected[i] = spot->item;
                focus_[i] = spot->index;
            }
    }
    rows_ = shared_.model.home_items();
    for (unsigned i = 0; i < rows_.size(); ++i)
    {
        for (unsigned row = 0; row < rows_[i].size(); ++row)
            if (rows_[i][row].id == selected[i])
                focus_[i] = static_cast<int>(row);
        focus_[i] = std::clamp(focus_[i], 0, std::max(0, int(rows_[i].size()) - 1));
        top_[i] = std::clamp(top_[i], std::max(0, focus_[i] - 4), focus_[i]);
    }
}

std::string HomeScreen::memory_row(const std::string &part) const
{
    return std::to_string(shared_.model.selected_source_id()) + "/" + part;
}

void HomeScreen::remember()
{
    FocusMemory &memory = shared_.session.focus;
    FocusSpot here;
    here.row = memory_row("column");
    here.index = column_;
    memory.remember("home", here);
    const auto i = static_cast<std::size_t>(column_);
    if (rows_[i].empty())
        return;
    FocusSpot spot;
    spot.row = memory_row(std::to_string(column_));
    spot.item = rows_[i][static_cast<std::size_t>(focus_[i])].id;
    spot.index = focus_[i];
    memory.remember("home", spot);
}
InlineState HomeScreen::list_state() const
{
    const Model &model = shared_.model;
    ListState state;
    const auto *source = model.saved_source(model.selected_source_id());
    state.source = source ? source_display_name(*source) : std::string();
    state.any_source = true;
    state.has_list = model.source_empty();
    state.cancelled = model.channels_cancelled();
    state.source_has_none = model.source_empty();
    return shared_.messages.inline_for(state);
}
void HomeScreen::handle(const InputFrame &input, ui::Feedback &feedback)
{
    update();
    if (no_source() || waiting() || no_list())
    {
        if (input.is_pressed(Action::confirm) && no_source())
        {
            wants_sources_ = true;
            feedback.play(audio::Cue::select);
        }
        else if (input.is_pressed(Action::confirm) && no_list() &&
                 list_state().empty.action == widgets::EmptyAction::try_again)
        {
            shared_.model.refresh(true);
            feedback.play(audio::Cue::select);
        }
        return;
    }
    if (input.nav == Direction::left || input.nav == Direction::right)
    {
        const int next = std::clamp(column_ + (input.nav == Direction::left ? -1 : 1), 0, 2);
        if (next != column_)
            feedback.play(audio::Cue::focus);
        else if (!input.nav_repeat)
            feedback.play(audio::Cue::error, 1.0f, 0.0f, 0.6f);
        column_ = next;
        remember();
    }
    else if (input.nav == Direction::up || input.nav == Direction::down ||
             input.is_pressed(Action::jump_prev) || input.is_pressed(Action::jump_next))
    {
        const int move = input.is_pressed(Action::jump_prev)   ? -5
                         : input.is_pressed(Action::jump_next) ? 5
                         : input.nav == Direction::up          ? -1
                                                               : 1;
        const int next =
            std::clamp(focus_[column_] + move, 0, std::max(0, int(rows_[column_].size()) - 1));
        if (next != focus_[column_])
            feedback.play(audio::Cue::focus);
        else if (!input.nav_repeat)
            feedback.play(audio::Cue::error, 1.0f, 0.0f, 0.6f);
        focus_[column_] = next;
        top_[column_] =
            std::clamp(top_[column_], std::max(0, focus_[column_] - 4), focus_[column_]);
        remember();
    }
    else if (input.is_pressed(Action::confirm) && rows_[column_].empty())
    {
        wants_live_ = true; // an empty column's way on
        feedback.play(audio::Cue::select);
    }
    else if (input.is_pressed(Action::confirm))
    {
        const auto &item = rows_[column_][focus_[column_]];
        const bool ok = shared_.model.play_home(item.id, item.on_demand);
        feedback.play(ok ? audio::Cue::select : audio::Cue::error);
        if (!ok)
            shared_.messages.unplayable(item.on_demand ? !shared_.model.parental().unlocked()
                                                       : shared_.model.channel_locked(item.id),
                                        shared_.model.viewing_reason());
    }
}
std::vector<ArtWant> HomeScreen::image_urls() const
{
    std::vector<ArtWant> result;
    for (unsigned column = 0; column < rows_.size(); ++column)
        for (int row = top_[column]; row < int(rows_[column].size()) && row < top_[column] + 5;
             ++row)
            if (!rows_[column][row].logo.empty())
                result.emplace_back(rows_[column][row].logo,
                                    rows_[column][row].on_demand ? ArtRole::poster : ArtRole::logo,
                                    int(column) == column_ && row == focus_[column]
                                        ? ArtPriority::focused
                                        : ArtPriority::visible);
    return result;
}
void HomeScreen::draw(ui::Canvas &canvas) const
{
    const auto &theme = shared_.theme;
    const auto &fonts = canvas.fonts;
    auto &list = canvas.list;
    const char *titles[] = {tr("Continue watching"), tr("Favorites"), tr("On your usual channels")};
    const char *empty[] = {
        tr("Your unfinished movies, episodes and last live channel appear here."),
        tr("Favorite a channel in Live TV to keep it here."),
        tr("Watch channels to build this list. Program details appear when a guide is available.")};
    // No source, or the first list on its way: one state stands in for the three columns.
    if (no_source())
    {
        ListState state;
        state.any_source = false;
        widgets::draw_empty(list, fonts, 960.0f, 400.0f, 1100.0f,
                            shared_.messages.inline_for(state).empty, shared_.screen_focused,
                            shared_.focus_pop.value());
        return;
    }
    if (no_list())
    {
        widgets::draw_empty(list, fonts, 960.0f, 400.0f, 1100.0f, list_state().empty,
                            shared_.screen_focused, shared_.focus_pop.value());
        return;
    }
    if (waiting())
    {
        if (widgets::LoadTimer::stage(shared_.model.channels_started_ms(),
                                      shared_.messages.now_ms()) != widgets::LoadStage::none)
            for (unsigned column = 0; column < 3; ++column)
                widgets::draw_skeleton(list, {kMargin + column * 584.0f, 232, 552, 112}, 1, 5,
                                       8.0f, shared_.clock, shared_.settings.reduced_motion);
        return;
    }
    // The focused title's backdrop behind the columns, as a hero.
    if (column_ >= 0 && column_ < int(rows_.size()) && focus_[column_] >= 0 &&
        focus_[column_] < int(rows_[column_].size()))
        if (const auto &item = rows_[column_][focus_[column_]]; item.on_demand && !item.logo.empty())
        {
            const ArtState state = shared_.art.state(item.logo, ArtRole::poster);
            widgets::draw_backdrop(list, widgets::BackdropKind::home, {0, 0, kWidth, kHeight},
                                   tone::night,
                                   {state.backdrop, art_view(shared_, state, ArtRole::poster).opacity});
        }
    const std::string_view waiting = shared_.model.home_play_id();
    const auto wait = widgets::LoadTimer::stage(shared_.model.home_play_started_ms(),
                                                shared_.messages.now_ms());
    for (unsigned column = 0; column < rows_.size(); ++column)
    {
        const float x = kMargin + column * 584;
        ui::text(list, fonts.semibold, titles[column], x, 204, 27, theme.text);
        if (rows_[column].empty())
        {
            if (int(column) == column_ && shared_.screen_focused)
                draw_focus(list, {x, 232, 552, 592}, 18, FocusKind::large,
                           shared_.focus_pop.value());
            list.rounded_rect({x, 232, 552, 592}, 18, kWhite.with_alpha(.025f));
            if (int(column) == column_)
                list.rounded_rect({x + 8, 252, 5, 52}, 2, tone::accent);
            ui::paragraph(list, fonts.regular, empty[column], x + 24, 298, 24, 504, 38,
                          theme.text_muted, 8);
        }
        for (int row = top_[column]; row < int(rows_[column].size()) && row < top_[column] + 5;
             ++row)
        {
            const auto &item = rows_[column][row];
            const float y = 232 + (row - top_[column]) * 120;
            const bool selected = int(column) == column_ && row == focus_[column];
            if (selected && shared_.screen_focused)
                draw_focus(list, {x, y, 552, 112}, 15, FocusKind::stacked,
                           shared_.focus_pop.value());
            list.rounded_rect({x, y, 552, 112}, 15, kWhite.with_alpha(selected ? .12f : .035f));
            if (selected)
                list.rounded_rect({x + 7, y + 14, 5, 84}, 2, tone::accent);
            const bool spinning = item.id == waiting && wait != widgets::LoadStage::none;
            const float text_x = x + 92, width = x + (spinning ? 492 : 532) - text_x;
            const auto name =
                !item.title.empty()
                    ? saved_episode_text(item.title, item.numbered_episode)
                    : std::string(item.on_demand ? tr("Untitled") : tr("Unnamed channel"));
            {
                // A poster at 2:3, a logo on its plate; waiting, a block; none, initials.
                const auto role = item.on_demand ? ArtRole::poster : ArtRole::logo;
                const auto &face = face_for(fonts, fonts.semibold, name);
                const std::string words = readable(face, name);
                auto art = art_view(shared_, item.logo, role, selected);
                art.title = words;
                art.face = &face;
                const Rect box = item.on_demand ? Rect{x + 23, y + 22, 46, 69}
                                                : Rect{x + 16, y + 22, 60, 68};
                widgets::draw_art(list, shared_, box, 8, art);
            }
            const auto about =
                saved_season_text(group_text(item.id, item.detail), item.numbered_episode);
            const auto &title = face_for(fonts, fonts.semibold, name);
            const auto &detail = face_for(fonts, fonts.regular, about);
            ui::text(list, title, title.font->fit(readable(title, name), 24, width), text_x, y + 34,
                     24, theme.text);
            ui::text(list, detail, detail.font->fit(readable(detail, about), 20, width), text_x,
                     y + 66, 20, theme.text_muted);
            // A press that waits for its episodes: past 1 s a spinner on the tile; Back cancels.
            if (spinning)
                widgets::draw_busy(list, x + 516, y + 56, 12.0f, tone::cream, shared_.clock,
                                   shared_.settings.reduced_motion);
            if (item.on_demand)
            {
                const auto minutes = item.position_us / 60000000;
                const auto text = locale::count("%s min watched", "%s min watched", minutes);
                ui::text(list, fonts.regular, text, text_x, y + 94, 18, theme.text_muted);
                if (item.duration_us)
                {
                    const float fraction =
                        std::clamp(float(double(item.position_us) / item.duration_us), 0.f, 1.f);
                    list.rounded_rect({x + 18, y + 106, 516 * fraction, 3}, 1, tone::accent);
                }
            }
        }
    }
    const auto *source = shared_.model.saved_source(shared_.model.selected_source_id());
    const std::string scope = locale::fill(
        tr("Current source: %s"), {source ? source_display_name(*source) : tr("None yet")});
    const auto &face = face_for(fonts, fonts.regular, scope);
    ui::text(list, face, face.font->fit(readable(face, scope), 22, 1728), kMargin, 931, 22,
             theme.text_muted);
}
} // namespace ptv
