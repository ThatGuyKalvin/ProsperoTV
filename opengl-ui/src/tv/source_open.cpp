// ProsperoTV - Reads a source's saved list, with all that is shown beside it, on a job.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/source_open.hpp"

namespace ptv
{
ListTimes list_times(const ListFiles &files)
{
    ListTimes times;
    for (const auto &[row, file] : files)
        if (const auto written = saved_list_unix(file))
            times[row] = written;
    return times;
}
bool ResultFiles::add_to(iptv::Catalog &catalog) const
{
    const bool played = !unread(add_playback_results(history, catalog));
    if (!gate->try_acquire(checks))
        return false;
    {
        const jobs::DiskScope disk(jobs::Disk::bulk, "CheckStore::apply");
        CheckStore::apply(checks, catalog, check_identity);
    }
    gate->release(checks);
    return played;
}
void OpenJob::run()
{
    const Resource turn(*this);
    const auto stopping = [this] { return cancelled() || interrupted(); };
    if (!checkpoint(jobs::point::read_open) || interrupted())
        return;
    times = list_times(lists);
    {
        const CacheTurn held(results.gate, file, stopping);
        if (!held)
            return;
        status = read_live_list(file, source_id, &store(), list);
    }
    if (stopping())
        return;
    if (status == iptv::StoreStatus::ok)
    {
        checks_read = results.add_to(list.catalog);
        index.build(list.catalog, names);
    }
    finished = !stopping();
}
void ResultsJob::run()
{
    const Resource turn(*this);
    const auto stopping = [this] { return cancelled() || interrupted(); };
    if (!checkpoint(jobs::point::read_open) || interrupted())
        return;
    times = list_times(lists);
    if (!files.history.empty())
    {
        history_unread = unread(read_playback_results(files.history, files.source, played));
        const CacheTurn held(files.gate, files.checks, stopping);
        if (!held)
            return;
        checked = CheckStore::read(files.checks, files.check_identity);
    }
    finished = !stopping();
}
} // namespace ptv
