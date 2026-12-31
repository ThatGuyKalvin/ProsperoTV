// ProsperoTV - A column of items grouped by source under headers that open and close.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"
#include "tv/widgets/row.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ptv::widgets
{

struct GroupItem
{
    std::string key;
    std::string label;
};

struct SourceGroup
{
    std::string key;       // the source's row id
    std::string name;      // beside its dot, always
    std::size_t position = 0; // the source's place: its dot
    std::vector<GroupItem> items;
};

enum class GroupEvent : std::uint8_t
{
    none,
    moved,
    toggled,   // Cross on a header; the focus stays on it
    activated, // Cross on an item: see focused_item()
    refused,   // an end, or Left with nowhere to go
};

// - Each group has a 52 px header: the dot, the name, then ▾ open or ▸ closed (◂ in RTL).
// - Cross on a header toggles it; L1/R1 go to the previous or next group's header; Left from an
//   item goes to its header.
// - Open at first: the first group and the group of the chosen item.
// - With one group there are no headers: its items are the whole column.
// - open_keys() is what a screen keeps in FocusMemory.
class SourceGroups
{
  public:
    static constexpr float kHeaderH = 52.0f;
    static constexpr float kItemH = 72.0f;
    static constexpr float kGap = 8.0f;

    void set_bounds(const Rect &bounds)
    {
        bounds_ = bounds;
    }
    // Keeps the focus by key; groups seen for the first time open by the rule above.
    void set(std::vector<SourceGroup> groups);
    // The chosen item: its group opens, and a check mark shows on it.
    void choose(std::string_view item_key);
    bool headers() const
    {
        return groups_.size() > 1;
    }
    std::vector<std::string> open_keys() const;
    void set_open(const std::vector<std::string> &keys);
    bool is_open(std::string_view group_key) const;

    GroupEvent handle(const InputFrame &input);
    // The focused row: a header (item empty) or an item.
    const std::string &focused_group() const
    {
        return focus_group_;
    }
    const std::string &focused_item() const
    {
        return focus_item_;
    }

    // The rows shown, top to bottom.
    struct Line
    {
        int group = 0;
        int item = -1; // -1: the header
    };
    std::vector<Line> lines() const;
    int focus_line() const;

    // Draws the rows in view; `pop` the ring's arrival, 0 without focus.
    void draw(gfx::DrawList &list, const ui::Fonts &fonts, bool focused, float pop) const;

  private:
    struct Open
    {
        std::string key;
        bool open = false;
    };
    float height_of(const Line &line) const;
    void focus_line(const std::vector<Line> &lines, int index);
    void scroll_to(const std::vector<Line> &lines, int index);
    int group_of(std::string_view key) const;

    std::vector<SourceGroup> groups_;
    std::vector<Open> open_;
    std::string chosen_;
    std::string focus_group_, focus_item_;
    Rect bounds_{kMargin, 200.0f, 520.0f, 760.0f};
    int top_ = 0; // the first line in view
};

} // namespace ptv::widgets
