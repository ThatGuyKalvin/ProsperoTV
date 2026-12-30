// ProsperoTV - Reads a source's saved channel list, off the UI thread.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/live_list.hpp"
#include "tv/workers.hpp"
#include <sys/stat.h>

namespace ptv
{
namespace
{
constexpr unsigned kOldestVersion = 5; // older ones lack fields the app needs
}
iptv::StoreStatus read_live_list(const std::string &file, std::uint64_t source,
                                 const iptv::StoreControl *control, LiveList &out)
{
    out = {};
    iptv::StoreLimits limits;
    limits.control = control;
    limits.remove_backup = true; // the caller holds the file's turn
    iptv::StoreReport report;
    const jobs::DiskScope disk(jobs::Disk::bulk, "read_live_list");
    auto status = iptv::LoadCatalog(file, &out.catalog, limits, &report);
    if (status == iptv::StoreStatus::ok && (report.catalog_version < kOldestVersion ||
                                            out.catalog.source_id != source || out.catalog.empty()))
        status = iptv::StoreStatus::not_found;
    if (status != iptv::StoreStatus::ok)
    {
        out = {};
        return status;
    }
    out.saved_unix = report.saved_unix;
    out.version = report.catalog_version;
    return status;
}
iptv::StoreStatus add_playback_results(const std::string &file, iptv::Catalog &catalog)
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "add_playback_results");
    return iptv::LoadPlaybackResults(file, catalog.source_id, &catalog);
}
iptv::StoreStatus read_playback_results(const std::string &file, std::uint64_t source,
                                        std::vector<iptv::PlaybackResult> &results)
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "read_playback_results");
    return iptv::ReadPlaybackResults(file, source, &results);
}
unsigned apply_playback_results(const std::vector<iptv::PlaybackResult> &results,
                                iptv::Catalog &catalog)
{
    unsigned changed = 0;
    for (const auto &result : results)
    {
        const auto index = catalog.Find(result.channel);
        if (index == iptv::Catalog::npos)
            continue;
        const auto status =
            result.playable ? iptv::PlaybackStatus::playable : iptv::PlaybackStatus::failed;
        const auto channel = catalog[index];
        if (channel.playback_status == status && channel.playback_result == result.result &&
            channel.playback_checked_unix == result.checked_unix)
            continue;
        catalog.SetPlayback(index, status, result.result, result.checked_unix);
        ++changed;
    }
    return changed;
}
std::int64_t saved_list_unix(const std::string &file)
{
    struct stat info
    {
    };
    return stat(file.c_str(), &info) == 0 && info.st_mtime > 0
               ? static_cast<std::int64_t>(info.st_mtime)
               : 0;
}
} // namespace ptv
