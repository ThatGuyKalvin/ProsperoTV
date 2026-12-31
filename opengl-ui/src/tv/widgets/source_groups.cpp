// ProsperoTV - A column of items grouped by source under headers that open and close.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/source_groups.hpp"

#include "tv/widgets/tokens.hpp"

#include <algorithm>

namespace ptv::widgets
{

int SourceGroups::group_of(std::string_view key) const
{
    for (std::size_t g = 0; g < groups_.size(); ++g)
        for (const GroupItem &item : groups_[g].items)
            if (item.key == key)
                return static_cast<int>(g);
    return -1;
}

bool SourceGroups::is_open(std::string_view group_key) const
{
    if (!headers())
        return true;
    for (const Open &open : open_)
        if (open.key == group_key)
            return open.open;
    return false;
}

void SourceGroups::set(std::vector<SourceGroup> groups)
{
    int was = -1; // the focused group's place, for when it goes
    for (std::size_t g = 0; g < groups_.size(); ++g)
        if (groups_[g].key == focus_group_)
            was = static_cast<int>(g);
    groups_ = std::move(groups);
    const bool gone = std::none_of(groups_.begin(), groups_.end(), [&](const SourceGroup &group)
                                   { return group.key == focus_group_; });
    if (gone && was >= 0 && !groups_.empty())
    {
        // The next group's first line, else the previous one's.
        const int last = static_cast<int>(groups_.size()) - 1;
        const SourceGroup &group = groups_[static_cast<std::size_t>(std::min(was, last))];
        focus_group_ = group.key;
        focus_item_ = headers() || group.items.empty() ? std::string() : group.items[0].key;
    }
    const int chosen = group_of(chosen_);
    for (std::size_t g = 0; g < groups_.size(); ++g)
    {
        const std::string &key = groups_[g].key;
        if (std::none_of(open_.begin(), open_.end(), [&](const Open &o) { return o.key == key; }))
            open_.push_back({key, g == 0 || static_cast<int>(g) == chosen});
    }
    const std::vector<Line> shown = lines();
    const int at = focus_line();
    focus_line(shown, at >= 0 ? at : 0);
}

void SourceGroups::choose(std::string_view item_key)
{
    chosen_ = std::string(item_key);
    if (const int g = group_of(item_key); g >= 0)
        for (Open &open : open_)
            if (open.key == groups_[static_cast<std::size_t>(g)].key)
                open.open = true;
}

std::vector<std::string> SourceGroups::open_keys() const
{
    std::vector<std::string> keys;
    for (const Open &open : open_)
        if (open.open)
            keys.push_back(open.key);
    return keys;
}

void SourceGroups::set_open(const std::vector<std::string> &keys)
{
    for (const SourceGroup &group : groups_)
    {
        const bool open = std::find(keys.begin(), keys.end(), group.key) != keys.end();
        auto at = std::find_if(open_.begin(), open_.end(),
                               [&](const Open &o) { return o.key == group.key; });
        if (at == open_.end())
            open_.push_back({group.key, open});
        else
            at->open = open;
    }
    const std::vector<Line> shown = lines();
    const int at = focus_line();
    focus_line(shown, at >= 0 ? at : 0);
}

std::vector<SourceGroups::Line> SourceGroups::lines() const
{
    std::vector<Line> out;
    for (std::size_t g = 0; g < groups_.size(); ++g)
    {
        if (headers())
            out.push_back({static_cast<int>(g), -1});
        if (!is_open(groups_[g].key))
            continue;
        for (std::size_t i = 0; i < groups_[g].items.size(); ++i)
            out.push_back({static_cast<int>(g), static_cast<int>(i)});
    }
    return out;
}

int SourceGroups::focus_line() const
{
    const std::vector<Line> shown = lines();
    for (std::size_t n = 0; n < shown.size(); ++n)
    {
        const SourceGroup &group = groups_[static_cast<std::size_t>(shown[n].group)];
        if (group.key != focus_group_)
            continue;
        if (shown[n].item < 0 ? focus_item_.empty()
                              : group.items[static_cast<std::size_t>(shown[n].item)].key ==
                                    focus_item_)
            return static_cast<int>(n);
    }
    // An item whose group closed or that went: its group's header.
    if (headers())
        for (std::size_t n = 0; n < shown.size(); ++n)
            if (shown[n].item < 0 &&
                groups_[static_cast<std::size_t>(shown[n].group)].key == focus_group_)
                return static_cast<int>(n);
    return -1;
}

void SourceGroups::focus_line(const std::vector<Line> &shown, int index)
{
    if (shown.empty())
    {
        focus_group_.clear();
        focus_item_.clear();
        top_ = 0;
        return;
    }
    index = std::clamp(index, 0, static_cast<int>(shown.size()) - 1);
    const Line &line = shown[static_cast<std::size_t>(index)];
    const SourceGroup &group = groups_[static_cast<std::size_t>(line.group)];
    focus_group_ = group.key;
    focus_item_ = line.item < 0 ? std::string()
                                : group.items[static_cast<std::size_t>(line.item)].key;
    scroll_to(shown, index);
}

float SourceGroups::height_of(const Line &line) const
{
    return (line.item < 0 ? kHeaderH : kItemH) + kGap;
}

void SourceGroups::scroll_to(const std::vector<Line> &shown, int index)
{
    top_ = std::clamp(top_, 0, std::max(0, static_cast<int>(shown.size()) - 1));
    if (index < top_)
    {
        top_ = index;
        return;
    }
    // Down only as far as brings the focused row into view.
    for (;;)
    {
        float used = 0.0f;
        for (int n = top_; n <= index; ++n)
            used += height_of(shown[static_cast<std::size_t>(n)]);
        if (used <= bounds_.h || top_ >= index)
            return;
        ++top_;
    }
}

GroupEvent SourceGroups::handle(const InputFrame &input)
{
    const std::vector<Line> shown = lines();
    const int at = focus_line();
    if (shown.empty() || at < 0)
        return GroupEvent::refused;
    const Line line = shown[static_cast<std::size_t>(at)];
    if (input.is_pressed(Action::confirm))
    {
        if (line.item >= 0)
            return GroupEvent::activated;
        for (Open &open : open_)
            if (open.key == focus_group_)
                open.open = !open.open;
        focus_line(lines(), focus_line());
        return GroupEvent::toggled;
    }
    const bool next = input.is_pressed(Action::page_next);
    if (next || input.is_pressed(Action::page_prev))
    {
        if (!headers())
            return GroupEvent::refused;
        // R1 the next group's header; L1 this group's header, or the previous one's from it.
        int group = line.group + (next ? 1 : line.item < 0 ? -1 : 0);
        if (group < 0 || group >= static_cast<int>(groups_.size()))
            return GroupEvent::refused;
        for (std::size_t n = 0; n < shown.size(); ++n)
            if (shown[n].group == group && shown[n].item < 0)
                focus_line(shown, static_cast<int>(n));
        return GroupEvent::moved;
    }
    switch (input.nav)
    {
    case Direction::up:
        if (at == 0)
            return GroupEvent::refused;
        focus_line(shown, at - 1);
        return GroupEvent::moved;
    case Direction::down:
        if (at + 1 >= static_cast<int>(shown.size()))
            return GroupEvent::refused;
        focus_line(shown, at + 1);
        return GroupEvent::moved;
    case Direction::left:
        if (line.item < 0 || !headers())
            return GroupEvent::refused;
        focus_item_.clear();
        focus_line(shown, focus_line());
        return GroupEvent::moved;
    default:
        return GroupEvent::none;
    }
}

void SourceGroups::draw(gfx::DrawList &list, const ui::Fonts &fonts, bool focused,
                        float pop) const
{
    const std::vector<Line> shown = lines();
    const int at = focus_line();
    list.push_clip(bounds_.inset(-12.0f));
    float y = bounds_.y;
    for (int n = top_; n < static_cast<int>(shown.size()); ++n)
    {
        const Line &line = shown[static_cast<std::size_t>(n)];
        const float h = line.item < 0 ? kHeaderH : kItemH;
        if (y + h > bounds_.y + bounds_.h)
            break;
        const SourceGroup &group = groups_[static_cast<std::size_t>(line.group)];
        const Rect r{bounds_.x, y, bounds_.w, h};
        RowLook look;
        const bool here = focused && n == at;
        if (line.item < 0)
        {
            const Color dot = tone::source_dot(group.position);
            look.label = group.name;
            look.dot = &dot;
            look.header = true;
            look.text_size = metric::secondary;
            look.chevron = is_open(group.key) ? Chevron::open : Chevron::closed;
            draw_row(list, fonts, r, look, here, pop);
        }
        else
        {
            const GroupItem &item = group.items[static_cast<std::size_t>(line.item)];
            look.label = item.label;
            look.chosen = item.key == chosen_;
            draw_row(list, fonts, r, look, here, pop);
        }
        y += h + kGap;
    }
    list.pop_clip();
}

} // namespace ptv::widgets
