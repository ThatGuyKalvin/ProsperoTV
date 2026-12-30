// ProsperoTV - Reads a source's saved list, with all that is shown beside it, on a job.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tv/catalog_index.hpp"
#include "tv/live_list.hpp"
#include "tv/source_check.hpp"
#include "tv/workers.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace ptv
{
using ChannelNames = std::map<std::string, std::string, std::less<>>;

// What was found out about a source's channels: played ones, and those a source check tried.
struct ResultFiles
{
    std::string history, checks;
    std::uint64_t source = 0, check_identity = 0;
    CacheGate *gate = nullptr;
    // Nothing is waited for; false: some were left out, as the check's are being written or the
    // history could not be read.
    bool add_to(iptv::Catalog &catalog) const;
};
// Rows of saved lists, for when each was written.
using ListFiles = std::vector<std::pair<std::int64_t, std::string>>;
using ListTimes = std::map<std::int64_t, std::int64_t>;
ListTimes list_times(const ListFiles &files);

// One source's saved list, ready to be shown. It has copies of all it needs.
struct OpenJob final : jobs::Job
{
    explicit OpenJob(std::int64_t row) : Job(jobs::JobClass::source_open, row)
    {
    }
    std::string file;
    std::uint64_t source_id = 0;
    ResultFiles results;
    ChannelNames names; // the index is sorted by them
    ListFiles lists;
    // The answer, read once ended. Not finished: cut short (a close, an interrupt), asked again.
    LiveList list;
    CatalogIndex index;
    ListTimes times;
    iptv::StoreStatus status = iptv::StoreStatus::not_found; // of the list, once finished
    bool checks_read = true, finished = false;
    void run() override;
    void release_results() override
    {
        list = {};
        index = {};
    }
};

// The results alone, for the list already shown.
struct ResultsJob final : jobs::Job
{
    explicit ResultsJob(std::int64_t row) : Job(jobs::JobClass::results_load, row)
    {
    }
    ResultFiles files; // of the list shown; empty while there is none
    ListFiles lists;   // the rows whose times are wanted, instead of results
    // The answer, read once ended; not finished as above. Without the history when it could not be
    // read: asked again, a few times.
    std::vector<iptv::PlaybackResult> played;
    std::vector<CheckStore::Saved> checked;
    ListTimes times;
    bool history_unread = false, finished = false;
    void run() override;
};
} // namespace ptv
