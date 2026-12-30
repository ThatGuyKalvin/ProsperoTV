/* ProsperoTV - native PS5 IPTV client derived from ps5-native-app-boilerplate.
 * Copyright (C) 2026 BlackBearReloaded
 * SPDX-License-Identifier: GPL-3.0-or-later */

#ifndef IPTV_STORE_H
#define IPTV_STORE_H

#include "iptv_catalog.h"

#include <cstddef>
#include <cstdint>
#include <string>

struct sqlite3;

namespace iptv
{

// A quarter of a million channels are saved in about 70 MiB.
inline constexpr std::size_t kDefaultMaxStoreBytes = 256u * 1024u * 1024u;
inline constexpr std::size_t kDefaultMaxStoredRecordBytes = 32u * 1024u;
inline constexpr char kDefaultPlaybackHistoryPath[] =
    "/download0/prosperotv-playback-history.sqlite3";

// Ends a long save or read early: asked between rows and inside SQLite's own long steps. A save
// ended so leaves the saved file as it was.
struct StoreControl
{
    bool (*cancelled)(void *context) = nullptr;
    void *context = nullptr;
};
// Its watch over a database: SQLite's long steps end with it, and so does the wait for a lock,
// after busy_ms at the latest. It outlives its use of the database.
struct StoreWatch
{
    const StoreControl *control = nullptr;
    int busy_ms = 2000;
    void attach(sqlite3 *database) const;
    bool cancelled() const
    {
        return control && control->cancelled && control->cancelled(control->context);
    }
};

struct StoreLimits
{
    std::size_t max_file_bytes = kDefaultMaxStoreBytes;
    std::size_t max_record_bytes = kDefaultMaxStoredRecordBytes;
    std::size_t max_string_bytes = kDefaultMaxFieldBytes;
    std::size_t max_url_bytes = kDefaultMaxUrlBytes;
    std::size_t max_channels = kDefaultMaxChannels;
    std::size_t max_alternate_urls = kDefaultMaxAlternateUrls;
    std::size_t max_alternate_groups = kDefaultMaxAlternateGroups;
    bool allow_empty = false;
    // SQLite's whole-file quick_check after the read; off for caches rebuilt on any failure.
    bool quick_check = true;
    // The caller holds the file's turn (CacheGate): a backup a kill left after a swap goes once
    // the file reads.
    bool remove_backup = false;
    const StoreControl *control = nullptr;
};

enum class StoreStatus : std::uint8_t
{
    ok,
    invalid_argument,
    not_found,
    too_large,
    io_error,
    corrupt,
    unsupported_version,
    cancelled,
    out_of_memory,
};

struct StoreReport
{
    StoreStatus status = StoreStatus::ok;
    std::size_t records = 0;
    std::size_t bytes = 0;
    std::uint64_t saved_unix = 0;
    unsigned catalog_version = 0;
    // Where a save's time went.
    unsigned rows_ms = 0, extra_ms = 0, commit_ms = 0, check_ms = 0, swap_ms = 0;
};

// More tables for a catalog's file, written in its transaction: false drops the save. The
// file is then synced before it takes the old one's place.
struct StoreExtra
{
    bool (*write)(sqlite3 *database, void *context) = nullptr;
    void *context = nullptr;
    // The new file is whole and about to replace the old one, which until then may be read:
    // false drops the save.
    bool (*before_swap)(void *context) = nullptr;
};

StoreStatus SaveCatalog(const std::string &path, const Catalog &catalog,
                        const StoreLimits &limits = StoreLimits{}, StoreReport *report = nullptr,
                        const StoreExtra &extra = StoreExtra{});

// Puts `path`.new, whole and closed, in place of `path`. The old file and a journal beside it go
// aside as `path`.bak first, so no journal ever lies beside a file not its own. False keeps the
// old file and removes the new one. Nobody may have either open.
bool SwapInStaged(const std::string &path);
// The backup SwapInStaged left, and its journal; it may be open by nobody.
void RemoveBackup(const std::string &path);
// After a crash in or just after SwapInStaged: with no file at `path`, the backup takes its
// place, its journal first; with one, a backup still there is removed.
void RestoreSwapped(const std::string &path);
// A journal beside the file: a write in place was cut short.
bool HasJournal(const std::string &path);

StoreStatus LoadCatalog(const std::string &path, Catalog *catalog,
                        const StoreLimits &limits = StoreLimits{}, StoreReport *report = nullptr);

// Lets SQLite undo a write a crash cut short, which a read-only open cannot. A live writer's
// file is left alone, and so is one that cannot be recovered.
void RecoverCatalog(const std::string &path, const StoreControl *control = nullptr);

// A saved catalog's record count, save time, version and source without reading its rows. A
// backup a crash left takes its place first, as in LoadCatalog.
StoreStatus InspectCatalog(const std::string &path, StoreReport *report,
                           std::uint64_t *source_id = nullptr);

StoreStatus RecordPlaybackResult(const std::string &path, std::uint64_t source_id,
                                 const std::string &channel_id, bool playable, int result);

StoreStatus LoadPlaybackResults(const std::string &path, std::uint64_t source_id, Catalog *catalog,
                                const StoreLimits &limits = StoreLimits{});

// The rows LoadPlaybackResults puts into a catalog, for a catalog another thread has.
struct PlaybackResult
{
    std::string channel;
    bool playable = false;
    int result = 0;
    std::uint64_t checked_unix = 0;
};
StoreStatus ReadPlaybackResults(const std::string &path, std::uint64_t source_id,
                                std::vector<PlaybackResult> *results,
                                const StoreLimits &limits = StoreLimits{});

} // namespace iptv

#endif
