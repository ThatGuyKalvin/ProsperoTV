// ProsperoTV - Continue watching, favorites and usual channels.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tv/shared.hpp"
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

  private:
    // The column and each column's item, in the session's FocusMemory.
    void remember();
    // A memory key, by source: each source's Home keeps its own places.
    std::string memory_row(const std::string &part) const;

    Shared &shared_;
    std::array<std::vector<Model::HomeItem>, 3> rows_;
    std::array<int, 3> focus_{}, top_{};
    int column_ = 0;
    unsigned revision_ = ~0u, lists_revision_ = ~0u;
};
} // namespace ptv
