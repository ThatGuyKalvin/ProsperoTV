// ProsperoTV - Reads a source's saved channel list, off the UI thread.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "iptv_catalog.h"
#include "iptv_store.h"

#include <cstdint>
#include <string>
#include <vector>

namespace ptv
{
struct LiveList
{
    iptv::Catalog catalog;
    std::uint64_t saved_unix = 0;
    unsigned version = 0; // of the file's layout
};
// The file could not be read, for memory, the drive or its size: that says nothing of what it
// holds.
constexpr bool unread(iptv::StoreStatus status)
{
    return status == iptv::StoreStatus::io_error || status == iptv::StoreStatus::too_large ||
           status == iptv::StoreStatus::out_of_memory;
}
// `out` is empty unless ok; not_found: the file has no list of `source` that is of use.
iptv::StoreStatus read_live_list(const std::string &file, std::uint64_t source,
                                 const iptv::StoreControl *control, LiveList &out);
// The channels someone played, put into `catalog`.
iptv::StoreStatus add_playback_results(const std::string &file, iptv::Catalog &catalog);
// The same rows without a catalog.
iptv::StoreStatus read_playback_results(const std::string &file, std::uint64_t source,
                                        std::vector<iptv::PlaybackResult> &results);
// How many of them said something new.
unsigned apply_playback_results(const std::vector<iptv::PlaybackResult> &results,
                                iptv::Catalog &catalog);
// When a saved list was written; 0: there is none.
std::int64_t saved_list_unix(const std::string &file);
} // namespace ptv
