// ProsperoTV - Where the focus was on each screen, by item id: kept across playback.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <string_view>

namespace ptv
{

// One screen's place: the row (a chip, a group, a fold), the item in it, its neighbours by
// order (for when it is gone) and how far down the view the item sat.
struct FocusSpot
{
    std::string row;
    std::string item;
    std::string before, after; // the items either side of it, when it was remembered
    int index = 0;             // its place then, the last resort
    int offset = 0;            // rows between the top of the view and it
};

// Lives in UiSession, so it outlives every App. Keys are stable item ids, never positions.
class FocusMemory
{
  public:
    // Rows kept per screen; the one used longest ago goes first.
    static constexpr std::size_t kRowsPerScreen = 256;

    // One spot per screen and row (spot.row): each chip keeps its own place.
    void remember(std::string_view screen, FocusSpot spot);
    // The spot kept for that screen and row, or null. Finding it counts as a use.
    const FocusSpot *find(std::string_view screen, std::string_view row) const;
    void clear()
    {
        spots_.clear();
        rows_.clear();
    }
    bool empty() const
    {
        return spots_.empty();
    }

    // Where the remembered item is now in a list of `count`: the item itself, else its
    // nearest neighbour (after, then before), else its old place clamped. -1 for an empty
    // list. `position` gives an id's place or -1.
    static int seek(const FocusSpot &spot, int count,
                    const std::function<int(std::string_view)> &position);

  private:
    struct Entry
    {
        std::string screen;
        FocusSpot spot;
        mutable unsigned long used = 0;
    };
    static std::string key(std::string_view screen, std::string_view row);
    std::map<std::string, Entry, std::less<>> spots_;
    std::map<std::string, std::size_t, std::less<>> rows_; // per screen: a write never counts
    mutable unsigned long clock_ = 0;
};

} // namespace ptv
