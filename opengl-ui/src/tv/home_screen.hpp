// ProsperoTV - Continue watching, favorites and usual channels.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tv/shared.hpp"
#include <utility>
namespace ptv
{
class HomeScreen
{
  public:
    explicit HomeScreen(Shared &shared) : shared_(shared)
    {
    }
    void update();
    void handle(const InputFrame &, ui::Feedback &);
    bool at_top() const
    {
        return focus_[static_cast<std::size_t>(column_)] == 0;
    }
    void draw(ui::Canvas &) const;
    std::vector<ArtWant> image_urls() const;
    // No source: Add source stands in for the columns.
    bool no_source() const
    {
        return !shared_.model.is_set_up(shared_.model.active_source());
    }
    // The first list is on its way: a skeleton, nothing to watch yet.
    bool waiting() const
    {
        return !no_source() && !shared_.model.has_catalog() &&
               shared_.model.channels_started_ms().has_value();
    }
    // No list to show and none coming: said as Live TV says it, with its one button.
    bool no_list() const
    {
        return !no_source() && !shared_.model.has_catalog() && !waiting();
    }
    InlineState list_state() const;
    // Nothing to focus while waiting, or in a state with no button.
    bool takes_focus() const
    {
        return !waiting() &&
               (!no_list() || list_state().empty.action != widgets::EmptyAction::none);
    }
    // Add source was pressed: taken once.
    bool take_wants_sources()
    {
        return std::exchange(wants_sources_, false);
    }
    // The focused column has nothing: its Cross browses Live TV instead of watching.
    bool column_empty() const
    {
        return rows_[static_cast<std::size_t>(column_)].empty();
    }
    bool take_wants_live()
    {
        return std::exchange(wants_live_, false);
    }

  private:
    // The column and each column's item, in the session's FocusMemory.
    void remember();
    // A memory key, by source: each source's Home keeps its own places.
    std::string memory_row(const std::string &part) const;

    Shared &shared_;
    std::array<std::vector<Model::HomeItem>, 3> rows_;
    std::array<int, 3> focus_{}, top_{};
    int column_ = 0;
    bool wants_sources_ = false, wants_live_ = false;
    unsigned revision_ = ~0u, lists_revision_ = ~0u;
};
} // namespace ptv
