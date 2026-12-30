// ProsperoTV - Where the focus was on each screen, by item id.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/focus_memory.hpp"

#include <algorithm>

namespace ptv
{

std::string FocusMemory::key(std::string_view screen, std::string_view row)
{
    std::string out(screen);
    out += '\x1f';
    out += row;
    return out;
}

void FocusMemory::remember(std::string_view screen, FocusSpot spot)
{
    const auto [at, added] = spots_.try_emplace(key(screen, spot.row));
    Entry &entry = at->second;
    entry.screen = screen;
    entry.spot = std::move(spot);
    entry.used = ++clock_;
    if (!added)
        return; // a row kept already: nothing to count or let go
    auto count = rows_.find(screen);
    if (count == rows_.end())
        count = rows_.emplace(std::string(screen), 0).first;
    if (++count->second <= kRowsPerScreen)
        return;
    // Past the cap: the screen's row used longest ago goes.
    auto oldest = spots_.end();
    for (auto row = spots_.begin(); row != spots_.end(); ++row)
        if (row->second.screen == screen &&
            (oldest == spots_.end() || row->second.used < oldest->second.used))
            oldest = row;
    spots_.erase(oldest);
    --count->second;
}

const FocusSpot *FocusMemory::find(std::string_view screen, std::string_view row) const
{
    const auto found = spots_.find(key(screen, row));
    if (found == spots_.end())
        return nullptr;
    found->second.used = ++clock_;
    return &found->second.spot;
}

int FocusMemory::seek(const FocusSpot &spot, int count,
                      const std::function<int(std::string_view)> &position)
{
    if (count <= 0)
        return -1;
    for (const std::string *id : {&spot.item, &spot.after, &spot.before})
        if (!id->empty())
            if (const int at = position(*id); at >= 0 && at < count)
                return at;
    return std::clamp(spot.index, 0, count - 1);
}

} // namespace ptv
