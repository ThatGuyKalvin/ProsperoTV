/* ProsperoTV - native PS5 IPTV client derived from ps5-native-app-boilerplate.
 * Copyright (C) 2026 BlackBearReloaded
 * SPDX-License-Identifier: GPL-3.0-or-later */

#include "iptv_store.h"

#include <sqlite3.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <climits>
#include <cstdio>
#include <ctime>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

namespace iptv
{
namespace
{

// The version written, and the oldest one still read.
constexpr int kSchemaVersion = 7;
constexpr int kOldestSchemaVersion = 1;
constexpr int kPlaybackSchemaVersion = 1;

StoreStatus MapSqlite(int result)
{
    switch (result)
    {
    case SQLITE_OK:
    case SQLITE_DONE:
    case SQLITE_ROW:
        return StoreStatus::ok;
    case SQLITE_CORRUPT:
    case SQLITE_NOTADB:
    case SQLITE_SCHEMA:
        return StoreStatus::corrupt;
    case SQLITE_NOMEM:
        return StoreStatus::out_of_memory;
    case SQLITE_TOOBIG:
        return StoreStatus::too_large;
    case SQLITE_MISUSE:
    case SQLITE_RANGE:
        return StoreStatus::invalid_argument;
    default:
        return StoreStatus::io_error;
    }
}

// Why the statement just finalized gave no answer. No error, or a table that is not there: the
// file does not hold it.
StoreStatus Failure(sqlite3 *database)
{
    const int error = sqlite3_errcode(database);
    const StoreStatus status = MapSqlite(error);
    return status == StoreStatus::ok || error == SQLITE_ERROR ? StoreStatus::corrupt : status;
}

bool Cancelled(const StoreLimits &limits)
{
    return StoreWatch{limits.control}.cancelled();
}

// Max for a missing file; a folder has no size. One that cannot be opened is there: whoever opens
// it finds out. It is not tried here: closing it would drop every lock this process has on it,
// SQLite's too.
std::size_t FileSize(const std::string &path)
{
    struct stat file
    {
    };
    if (stat(path.c_str(), &file) != 0 || file.st_size < 0)
        return std::numeric_limits<std::size_t>::max();
    return S_ISREG(file.st_mode) ? static_cast<std::size_t>(file.st_size) : 0;
}

bool Exists(const std::string &path)
{
    return FileSize(path) != std::numeric_limits<std::size_t>::max();
}

std::string JournalOf(const std::string &path)
{
    return path + "-journal";
}

// With no file at `path`, a journal still there belongs to the backup, or to nothing.
bool SettleJournal(const std::string &path, const std::string &backup)
{
    const std::string journal = JournalOf(path);
    if (!Exists(journal))
        return true;
    if (Exists(backup) && !Exists(JournalOf(backup)))
        return std::rename(journal.c_str(), JournalOf(backup).c_str()) == 0;
    return std::remove(journal.c_str()) == 0;
}

bool Execute(sqlite3 *database, const char *sql)
{
    char *message = nullptr;
    const int result = sqlite3_exec(database, sql, nullptr, nullptr, &message);
    sqlite3_free(message);
    return result == SQLITE_OK;
}

bool BindText(sqlite3_stmt *statement, int index, const std::string &value)
{
    return sqlite3_bind_text(statement, index, value.c_str(), static_cast<int>(value.size()),
                             SQLITE_TRANSIENT) == SQLITE_OK;
}

// A catalog's text stays where it is until the row is written: no copy is made.
bool BindCatalogText(sqlite3_stmt *statement, int index, std::string_view value)
{
    return sqlite3_bind_text(statement, index, value.data() != nullptr ? value.data() : "",
                             static_cast<int>(value.size()), SQLITE_STATIC) == SQLITE_OK;
}

std::string ReadText(sqlite3_stmt *statement, int column)
{
    const unsigned char *value = sqlite3_column_text(statement, column);
    const int bytes = sqlite3_column_bytes(statement, column);
    return value && bytes > 0
               ? std::string(reinterpret_cast<const char *>(value), static_cast<std::size_t>(bytes))
               : std::string{};
}

// The column as it lies in the row: good until the statement steps again.
std::string_view ColumnText(sqlite3_stmt *statement, int column)
{
    const unsigned char *value = sqlite3_column_text(statement, column);
    const int bytes = sqlite3_column_bytes(statement, column);
    return value && bytes > 0 ? std::string_view(reinterpret_cast<const char *>(value),
                                                 static_cast<std::size_t>(bytes))
                              : std::string_view();
}

bool Fits(std::string_view value, std::size_t limit)
{
    return value.size() <= limit && value.size() <= static_cast<std::size_t>(INT_MAX);
}

bool ValidChannel(const ChannelView &channel, const StoreLimits &limits)
{
    if (channel.id.empty() || channel.name.empty() || channel.url.empty() ||
        channel.media_kind > MediaKind::episode)
        return false;
    const std::string_view fields[] = {
        channel.id,
        channel.name,
        channel.tvg_id,
        channel.tvg_name,
        channel.tvg_logo,
        channel.group_title,
        channel.tvg_country,
        channel.tvg_language,
        channel.http_user_agent,
        channel.http_referrer,
        channel.channel_number,
        channel.catchup,
        channel.catchup_source,
        channel.catchup_days,
        channel.portal_command,
    };
    for (const std::string_view field : fields)
    {
        if (!Fits(field, limits.max_string_bytes))
            return false;
    }
    return Fits(channel.url, limits.max_url_bytes);
}

bool Prepare(sqlite3 *database, const char *sql, sqlite3_stmt **statement)
{
    return sqlite3_prepare_v2(database, sql, -1, statement, nullptr) == SQLITE_OK;
}

// Version 2: a channel's place in the list is its row, so the rows are written
// and read in order with no index beside them, and a channel's other addresses
// and categories name it by that place. Version 1 keyed every table by the
// channel's id and kept five indexes nothing read; it cost twice the space and
// several times the writing. Files of version 1 are still read.
bool CreateSchema(sqlite3 *database)
{
    return Execute(
        database,
        "PRAGMA journal_mode=MEMORY;"
        "PRAGMA synchronous=OFF;"
        "PRAGMA temp_store=MEMORY;"
        "CREATE TABLE metadata(key TEXT PRIMARY KEY NOT NULL,value INTEGER NOT NULL) WITHOUT ROWID;"
        "CREATE TABLE channels("
        "position INTEGER PRIMARY KEY,id TEXT NOT NULL,source_line INTEGER NOT NULL,"
        "name TEXT NOT NULL,url TEXT NOT NULL,tvg_id TEXT NOT NULL,"
        "tvg_name TEXT NOT NULL,tvg_logo TEXT NOT NULL,group_title TEXT NOT NULL,"
        "tvg_country TEXT NOT NULL,tvg_language TEXT NOT NULL,user_agent TEXT NOT NULL,"
        "referrer TEXT NOT NULL,catchup TEXT NOT NULL,catchup_source TEXT NOT NULL,catchup_days "
        "TEXT NOT NULL,portal_command TEXT NOT NULL,adult INTEGER NOT NULL CHECK(adult IN(0,1)),"
        "media_kind INTEGER NOT NULL CHECK(media_kind IN(0,1,2)),channel_number TEXT NOT NULL);"
        "CREATE TABLE guide_urls(url TEXT NOT NULL);"
        "CREATE TABLE alternate_urls(channel INTEGER NOT NULL,position INTEGER NOT NULL,"
        "url TEXT NOT NULL,PRIMARY KEY(channel,position)) WITHOUT ROWID;"
        "CREATE TABLE alternate_groups(channel INTEGER NOT NULL,position INTEGER NOT NULL,"
        "value TEXT NOT NULL,PRIMARY KEY(channel,position)) WITHOUT ROWID;"
        "PRAGMA user_version=7;");
}

bool CreatePlaybackSchema(sqlite3 *database)
{
    return Execute(database, "PRAGMA journal_mode=DELETE;"
                             "PRAGMA synchronous=FULL;"
                             "CREATE TABLE IF NOT EXISTS playback_results("
                             "source_id INTEGER NOT NULL,channel_id TEXT NOT NULL,"
                             "playable INTEGER NOT NULL CHECK(playable IN(0,1)),"
                             "result INTEGER NOT NULL,checked_unix INTEGER NOT NULL,"
                             "PRIMARY KEY(source_id,channel_id)) WITHOUT ROWID;"
                             "CREATE INDEX IF NOT EXISTS playback_results_checked "
                             "ON playback_results(checked_unix);"
                             "PRAGMA user_version=1;");
}

bool InsertAlternates(sqlite3_stmt *statement, std::size_t channel, const TextList &values,
                      std::size_t limit_count, std::size_t limit_bytes)
{
    std::size_t position = 0;
    for (const std::string_view value : values)
    {
        if (position >= limit_count || !Fits(value, limit_bytes))
            return false;
        sqlite3_reset(statement);
        if (sqlite3_bind_int64(statement, 1, static_cast<sqlite3_int64>(channel)) != SQLITE_OK ||
            sqlite3_bind_int64(statement, 2, static_cast<sqlite3_int64>(position)) != SQLITE_OK ||
            !BindCatalogText(statement, 3, value) || sqlite3_step(statement) != SQLITE_DONE)
            return false;
        ++position;
    }
    return true;
}

bool InsertCatalog(sqlite3 *database, const Catalog &catalog, const StoreLimits &limits)
{
    sqlite3_stmt *channel_statement = nullptr;
    sqlite3_stmt *url_statement = nullptr;
    sqlite3_stmt *group_statement = nullptr;
    sqlite3_stmt *meta_statement = nullptr;
    const bool prepared =
        Prepare(database,
                "INSERT INTO channels(position,id,source_line,name,url,tvg_id,tvg_name,"
                "tvg_logo,group_title,tvg_country,tvg_language,user_agent,referrer,catchup,catchup_"
                "source,catchup_days,portal_command,adult,media_kind,channel_number)"
                "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                &channel_statement) &&
        Prepare(database, "INSERT INTO alternate_urls(channel,position,url) VALUES(?,?,?)",
                &url_statement) &&
        Prepare(database, "INSERT INTO alternate_groups(channel,position,value) VALUES(?,?,?)",
                &group_statement) &&
        Prepare(database, "INSERT INTO metadata(key,value) VALUES(?,?)", &meta_statement);
    if (!prepared)
    {
        sqlite3_finalize(channel_statement);
        sqlite3_finalize(url_statement);
        sqlite3_finalize(group_statement);
        sqlite3_finalize(meta_statement);
        return false;
    }

    const std::time_t saved_time = std::time(nullptr);
    bool ok = BindText(meta_statement, 1, std::string{"source_id"}) &&
              sqlite3_bind_int64(meta_statement, 2,
                                 static_cast<sqlite3_int64>(catalog.source_id)) == SQLITE_OK &&
              sqlite3_step(meta_statement) == SQLITE_DONE;
    if (ok)
    {
        sqlite3_reset(meta_statement);
        sqlite3_clear_bindings(meta_statement);
        ok = BindText(meta_statement, 1, std::string{"saved_unix"}) &&
             sqlite3_bind_int64(meta_statement, 2,
                                saved_time > 0 ? static_cast<sqlite3_int64>(saved_time) : 0) ==
                 SQLITE_OK &&
             sqlite3_step(meta_statement) == SQLITE_DONE;
    }
    const std::size_t count = catalog.size();
    for (std::size_t index = 0; ok && index < count; ++index)
    {
        const ChannelView channel = catalog[index];
        if (Cancelled(limits) || !ValidChannel(channel, limits))
        {
            ok = false;
            break;
        }
        sqlite3_reset(channel_statement);
        ok = sqlite3_bind_int64(channel_statement, 1, static_cast<sqlite3_int64>(index)) ==
                 SQLITE_OK &&
             BindCatalogText(channel_statement, 2, channel.id) &&
             sqlite3_bind_int64(channel_statement, 3, channel.source_line) == SQLITE_OK &&
             BindCatalogText(channel_statement, 4, channel.name) &&
             BindCatalogText(channel_statement, 5, channel.url) &&
             BindCatalogText(channel_statement, 6, channel.tvg_id) &&
             BindCatalogText(channel_statement, 7, channel.tvg_name) &&
             BindCatalogText(channel_statement, 8, channel.tvg_logo) &&
             BindCatalogText(channel_statement, 9, channel.group_title) &&
             BindCatalogText(channel_statement, 10, channel.tvg_country) &&
             BindCatalogText(channel_statement, 11, channel.tvg_language) &&
             BindCatalogText(channel_statement, 12, channel.http_user_agent) &&
             BindCatalogText(channel_statement, 13, channel.http_referrer) &&
             BindCatalogText(channel_statement, 14, channel.catchup) &&
             BindCatalogText(channel_statement, 15, channel.catchup_source) &&
             BindCatalogText(channel_statement, 16, channel.catchup_days) &&
             BindCatalogText(channel_statement, 17, channel.portal_command) &&
             sqlite3_bind_int(channel_statement, 18, channel.adult ? 1 : 0) == SQLITE_OK &&
             sqlite3_bind_int(channel_statement, 19, static_cast<int>(channel.media_kind)) ==
                 SQLITE_OK &&
             BindCatalogText(channel_statement, 20, channel.channel_number) &&
             sqlite3_step(channel_statement) == SQLITE_DONE &&
             InsertAlternates(url_statement, index, channel.alternate_urls,
                              limits.max_alternate_urls, limits.max_url_bytes) &&
             InsertAlternates(group_statement, index, channel.alternate_group_titles,
                              limits.max_alternate_groups, limits.max_string_bytes);
    }

    sqlite3_finalize(channel_statement);
    sqlite3_finalize(url_statement);
    sqlite3_finalize(group_statement);
    sqlite3_finalize(meta_statement);
    sqlite3_stmt *guide_statement = nullptr;
    ok = ok && catalog.guide_urls.size() <= 8 &&
         Prepare(database, "INSERT INTO guide_urls(url) VALUES(?)", &guide_statement);
    for (const auto &url : catalog.guide_urls)
    {
        if (!ok)
            break;
        sqlite3_reset(guide_statement);
        ok = Fits(url, limits.max_url_bytes) && BindText(guide_statement, 1, url) &&
             sqlite3_step(guide_statement) == SQLITE_DONE;
    }
    sqlite3_finalize(guide_statement);
    return ok;
}

bool QuickCheck(sqlite3 *database)
{
    sqlite3_stmt *statement = nullptr;
    if (!Prepare(database, "PRAGMA quick_check(1)", &statement))
        return false;
    const bool ok = sqlite3_step(statement) == SQLITE_ROW && ReadText(statement, 0) == "ok";
    sqlite3_finalize(statement);
    return ok;
}

void SetReport(StoreReport *report, StoreStatus status, std::size_t records, std::size_t bytes,
               std::uint64_t saved_unix = 0)
{
    if (!report)
        return;
    report->status = status;
    report->records = records;
    report->bytes = bytes;
    report->saved_unix = saved_unix;
    report->catalog_version = 0;
}

// What a failed step says: SQLite's own reason, or that the catalog itself
// could not be stored as it is.
StoreStatus FailureOf(int sqlite_result)
{
    return sqlite_result == SQLITE_OK || sqlite_result == SQLITE_ROW || sqlite_result == SQLITE_DONE
               ? StoreStatus::invalid_argument
               : MapSqlite(sqlite_result);
}

// Milliseconds since the last call.
class StageClock
{
  public:
    unsigned Lap()
    {
        const auto now = std::chrono::steady_clock::now();
        const auto spent = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_);
        last_ = now;
        return static_cast<unsigned>(spent.count());
    }

  private:
    std::chrono::steady_clock::time_point last_ = std::chrono::steady_clock::now();
};

} // namespace

bool SwapInStaged(const std::string &path)
{
    const std::string staging = path + ".new", backup = path + ".bak";
    // A crash may fall between any two steps: a journal always lies beside its own file, or
    // beside no file while its own is the backup (see LoadCatalog). Renames only ever go to a
    // free name. No directory sync: RestoreSwapped mends the orders the filesystem keeps. A power
    // cut that persists the rename of .new before the journal's can leave an old journal beside
    // the new file: the guide is then not read (Guide::load) and is downloaded again.
    const std::string backup_journal = JournalOf(backup);
    const bool had_primary = Exists(path);
    if (had_primary)
    {
        std::remove(backup.c_str());
        std::remove(backup_journal.c_str());
    }
    const bool cleared = !had_primary || std::rename(path.c_str(), backup.c_str()) == 0;
    if (!cleared || !SettleJournal(path, backup) || std::rename(staging.c_str(), path.c_str()) != 0)
    {
        if (had_primary && cleared)
        {
            if (Exists(backup_journal))
                std::rename(backup_journal.c_str(), JournalOf(path).c_str());
            std::rename(backup.c_str(), path.c_str());
        }
        std::remove(staging.c_str());
        return false;
    }
    return true;
}

void RemoveBackup(const std::string &path)
{
    const std::string backup = path + ".bak";
    std::remove(backup.c_str());
    std::remove(JournalOf(backup).c_str());
}

void RestoreSwapped(const std::string &path)
{
    const std::string backup = path + ".bak";
    if (Exists(path))
    {
        RemoveBackup(path); // a kill came after the swap, before the backup went
        return;
    }
    if (!Exists(backup))
        return;
    if (Exists(JournalOf(backup)) && !Exists(JournalOf(path)))
        (void)std::rename(JournalOf(backup).c_str(), JournalOf(path).c_str());
    (void)std::rename(backup.c_str(), path.c_str());
}

bool HasJournal(const std::string &path)
{
    return Exists(JournalOf(path));
}

StoreStatus SaveCatalog(const std::string &path, const Catalog &catalog, const StoreLimits &limits,
                        StoreReport *report, const StoreExtra &extra)
{
    SetReport(report, StoreStatus::invalid_argument, 0, 0);
    if (path.empty() || (!limits.allow_empty && catalog.empty()) ||
        catalog.size() > limits.max_channels || limits.max_file_bytes == 0)
    {
        return StoreStatus::invalid_argument;
    }

    const std::string staging = path + ".new";
    std::remove(staging.c_str());
    sqlite3 *database = nullptr;
    int result = sqlite3_open_v2(staging.c_str(), &database,
                                 SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
                                 nullptr);
    if (result != SQLITE_OK)
    {
        if (database)
            sqlite3_close_v2(database);
        std::remove(staging.c_str());
        const StoreStatus status = MapSqlite(result);
        SetReport(report, status, 0, 0);
        return status;
    }
    const StoreWatch watch{limits.control};
    watch.attach(database);
    StoreReport times;
    StageClock clock;
    // Larger pages take an eighth of the file calls; with its journal in memory, FULL costs
    // one sync, at the commit.
    bool ok = (!extra.write || Execute(database, "PRAGMA page_size=32768")) &&
              CreateSchema(database) &&
              (!extra.write || Execute(database, "PRAGMA synchronous=FULL")) &&
              Execute(database, "BEGIN IMMEDIATE") && InsertCatalog(database, catalog, limits);
    times.rows_ms = clock.Lap();
    ok = ok && !Cancelled(limits) && (!extra.write || extra.write(database, extra.context));
    times.extra_ms = clock.Lap();
    ok = ok && !Cancelled(limits) && Execute(database, "COMMIT");
    times.commit_ms = clock.Lap();
    ok = ok && !Cancelled(limits) && QuickCheck(database);
    times.check_ms = clock.Lap();
    result = ok ? SQLITE_OK : sqlite3_errcode(database);
    sqlite3_progress_handler(database, 0, nullptr, nullptr);
    if (!ok)
        Execute(database, "ROLLBACK");
    sqlite3_close_v2(database);
    ok = ok && !Cancelled(limits);
    if (!ok)
    {
        std::remove(staging.c_str());
        const StoreStatus status = Cancelled(limits) ? StoreStatus::cancelled : FailureOf(result);
        if (report)
            *report = times;
        SetReport(report, status, 0, 0);
        return status;
    }

    const std::size_t bytes = FileSize(staging);
    if (bytes == std::numeric_limits<std::size_t>::max() || bytes > limits.max_file_bytes)
    {
        std::remove(staging.c_str());
        SetReport(report, StoreStatus::too_large, 0, bytes);
        return StoreStatus::too_large;
    }

    if (extra.before_swap && !extra.before_swap(extra.context))
    {
        std::remove(staging.c_str());
        if (report)
            *report = times;
        SetReport(report, StoreStatus::cancelled, 0, 0);
        return StoreStatus::cancelled;
    }
    clock.Lap(); // the wait for its turn is no part of the swap
    if (!SwapInStaged(path))
    {
        SetReport(report, StoreStatus::io_error, 0, 0);
        return StoreStatus::io_error;
    }
    RemoveBackup(path);
    times.swap_ms = clock.Lap();
    if (report)
        *report = times;
    SetReport(report, StoreStatus::ok, catalog.size(), bytes);
    return StoreStatus::ok;
}

namespace
{

// A channel's other addresses or categories, from either version of the file:
// version 2 names the channel by its place, version 1 by its id.
bool LoadAlternates(sqlite3 *database, int version, bool urls, const StoreLimits &limits,
                    Catalog *loaded)
{
    const char *sql =
        urls ? (version == 1
                    ? "SELECT channel_id,url FROM alternate_urls ORDER BY channel_id,position"
                    : "SELECT channel,url FROM alternate_urls ORDER BY channel,position")
             : (version == 1
                    ? "SELECT channel_id,value FROM alternate_groups ORDER BY channel_id,position"
                    : "SELECT channel,value FROM alternate_groups ORDER BY channel,position");
    sqlite3_stmt *statement = nullptr;
    bool ok = Prepare(database, sql, &statement);
    while (ok && sqlite3_step(statement) == SQLITE_ROW)
    {
        std::size_t index = Catalog::npos;
        if (version == 1)
        {
            index = loaded->Find(ColumnText(statement, 0));
        }
        else
        {
            const sqlite3_int64 place = sqlite3_column_int64(statement, 0);
            if (place >= 0 && static_cast<std::uint64_t>(place) < loaded->size())
                index = static_cast<std::size_t>(place);
        }
        const std::string_view value = ColumnText(statement, 1);
        if (index == Catalog::npos)
        {
            ok = false;
        }
        else if (urls)
        {
            ok = Fits(value, limits.max_url_bytes) &&
                 (*loaded)[index].alternate_urls.size() < limits.max_alternate_urls &&
                 loaded->AddAlternateUrl(index, value);
        }
        else
        {
            ok = Fits(value, limits.max_string_bytes) &&
                 (*loaded)[index].alternate_group_titles.size() < limits.max_alternate_groups &&
                 loaded->AddAlternateGroup(index, value);
        }
    }
    sqlite3_finalize(statement);
    return ok;
}

} // namespace

void StoreWatch::attach(sqlite3 *database) const
{
    void *self = const_cast<StoreWatch *>(this);
    sqlite3_busy_handler(
        database,
        [](void *context, int tries)
        {
            const auto &watch = *static_cast<const StoreWatch *>(context);
            if (watch.cancelled() || tries >= watch.busy_ms / 10)
                return 0;
            sqlite3_sleep(10);
            return 1;
        },
        self);
    if (control)
        sqlite3_progress_handler(
            database, 1000, [](void *context)
            { return static_cast<const StoreWatch *>(context)->cancelled() ? 1 : 0; }, self);
}

void RecoverCatalog(const std::string &path, const StoreControl *control)
{
    if (!Exists(JournalOf(path)) || !Exists(path))
        return;
    sqlite3 *database = nullptr;
    if (sqlite3_open_v2(path.c_str(), &database, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK)
    {
        const StoreWatch watch{control, 250};
        watch.attach(database);
        Execute(database, "SELECT count(*) FROM sqlite_master"); // the first read rolls back
    }
    sqlite3_close_v2(database);
}

static StoreStatus LoadCatalogFile(const std::string &path, Catalog *catalog,
                                   const StoreLimits &limits, StoreReport *report)
{
    SetReport(report, StoreStatus::invalid_argument, 0, 0);
    if (path.empty() || !catalog)
        return StoreStatus::invalid_argument;
    RecoverCatalog(path, limits.control);
    const std::size_t bytes = FileSize(path);
    if (bytes == std::numeric_limits<std::size_t>::max())
    {
        SetReport(report, StoreStatus::not_found, 0, 0);
        return StoreStatus::not_found;
    }
    if (bytes > limits.max_file_bytes)
    {
        SetReport(report, StoreStatus::too_large, 0, bytes);
        return StoreStatus::too_large;
    }

    // One thread reads this connection: no per-call mutex.
    sqlite3 *database = nullptr;
    int result = sqlite3_open_v2(path.c_str(), &database,
                                 SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, nullptr);
    if (result != SQLITE_OK)
    {
        if (database)
            sqlite3_close_v2(database);
        const StoreStatus status = MapSqlite(result);
        SetReport(report, status, 0, bytes);
        return status;
    }
    const StoreWatch watch{limits.control};
    watch.attach(database);

    sqlite3_stmt *statement = nullptr;
    bool ok = Prepare(database, "PRAGMA user_version", &statement) &&
              sqlite3_step(statement) == SQLITE_ROW;
    const int version = ok ? sqlite3_column_int(statement, 0) : 0;
    sqlite3_finalize(statement);
    if (!ok || version < kOldestSchemaVersion || version > kSchemaVersion)
    {
        const StoreStatus status = ok ? StoreStatus::unsupported_version : Failure(database);
        sqlite3_close_v2(database);
        SetReport(report, status, 0, bytes);
        return status;
    }

    Catalog loaded;
    statement = nullptr;
    ok = Prepare(database, "SELECT value FROM metadata WHERE key='source_id'", &statement) &&
         sqlite3_step(statement) == SQLITE_ROW;
    if (ok)
        loaded.source_id = static_cast<std::uint64_t>(sqlite3_column_int64(statement, 0));
    sqlite3_finalize(statement);
    if (!ok) // before the next statement clears the reason
    {
        const StoreStatus status = Cancelled(limits) ? StoreStatus::cancelled : Failure(database);
        sqlite3_close_v2(database);
        SetReport(report, status, 0, bytes);
        return status;
    }

    std::uint64_t saved_unix = 0;
    statement = nullptr;
    const bool have_saved =
        Prepare(database, "SELECT value FROM metadata WHERE key='saved_unix'", &statement) &&
        sqlite3_step(statement) == SQLITE_ROW;
    if (have_saved)
    {
        const sqlite3_int64 value = sqlite3_column_int64(statement, 0);
        if (value > 0)
            saved_unix = static_cast<std::uint64_t>(value);
    }
    sqlite3_finalize(statement);

    std::size_t count = 0;
    statement = nullptr;
    ok = ok && Prepare(database, "SELECT count(*) FROM channels", &statement) &&
         sqlite3_step(statement) == SQLITE_ROW;
    if (ok)
    {
        const sqlite3_int64 value = sqlite3_column_int64(statement, 0);
        ok = (value > 0 || (value == 0 && limits.allow_empty)) &&
             static_cast<std::uint64_t>(value) <= limits.max_channels;
        if (ok)
            count = static_cast<std::size_t>(value);
    }
    sqlite3_finalize(statement);

    // Each row goes from SQLite's page into the catalog; nothing is copied
    // on the way.
    statement = nullptr;
    const std::string query =
        "SELECT id,source_line,name,url,tvg_id,tvg_name,tvg_logo,group_title,"
        "tvg_country,tvg_language,user_agent,referrer" +
        std::string(version >= 3 ? ",catchup,catchup_source,catchup_days" : "") +
        std::string(version >= 4 ? ",portal_command" : "") +
        std::string(version >= 5 ? ",adult" : "") + std::string(version >= 6 ? ",media_kind" : "") +
        std::string(version >= 7 ? ",channel_number" : "") + " FROM channels ORDER BY position";
    ok = ok && Prepare(database, query.c_str(), &statement);
    bool ended = false;
    while (ok && !(ended = Cancelled(limits)) && sqlite3_step(statement) == SQLITE_ROW)
    {
        ChannelView channel;
        channel.id = ColumnText(statement, 0);
        channel.source_id = loaded.source_id;
        channel.source_line = static_cast<std::uint32_t>(sqlite3_column_int64(statement, 1));
        channel.name = ColumnText(statement, 2);
        channel.url = ColumnText(statement, 3);
        channel.tvg_id = ColumnText(statement, 4);
        channel.tvg_name = ColumnText(statement, 5);
        channel.tvg_logo = ColumnText(statement, 6);
        channel.group_title = ColumnText(statement, 7);
        channel.tvg_country = ColumnText(statement, 8);
        channel.tvg_language = ColumnText(statement, 9);
        channel.http_user_agent = ColumnText(statement, 10);
        channel.http_referrer = ColumnText(statement, 11);
        if (version >= 3)
        {
            channel.catchup = ColumnText(statement, 12);
            channel.catchup_source = ColumnText(statement, 13);
            channel.catchup_days = ColumnText(statement, 14);
        }
        if (version >= 4)
            channel.portal_command = ColumnText(statement, 15);
        if (version >= 5)
        {
            const int adult = sqlite3_column_int(statement, 16);
            ok = sqlite3_column_type(statement, 16) == SQLITE_INTEGER && (adult == 0 || adult == 1);
            channel.adult = adult != 0;
        }
        if (version >= 6)
        {
            const sqlite3_int64 kind = sqlite3_column_int64(statement, 17);
            ok = ok && sqlite3_column_type(statement, 17) == SQLITE_INTEGER && kind >= 0 &&
                 kind <= 2;
            channel.media_kind = static_cast<MediaKind>(kind);
        }
        if (version >= 7)
            channel.channel_number = ColumnText(statement, 18);
        ok = ok && loaded.size() < count && ValidChannel(channel, limits) && loaded.Add(channel);
    }
    sqlite3_finalize(statement);
    ok = ok && loaded.size() == count;
    if (ok && version >= 3)
    {
        statement = nullptr;
        ok = Prepare(database, "SELECT url FROM guide_urls", &statement);
        int step = SQLITE_DONE;
        while (ok && (step = sqlite3_step(statement)) == SQLITE_ROW)
        {
            const auto url = ColumnText(statement, 0);
            ok = loaded.guide_urls.size() < 8 && Fits(url, limits.max_url_bytes);
            if (ok)
                loaded.guide_urls.emplace_back(url);
        }
        ok = ok && step == SQLITE_DONE;
        sqlite3_finalize(statement);
    }
    ok = ok && LoadAlternates(database, version, true, limits, &loaded) &&
         LoadAlternates(database, version, false, limits, &loaded);
    if (ok && limits.quick_check)
        ok = QuickCheck(database);
    result = ok ? SQLITE_OK : sqlite3_errcode(database);
    const StoreStatus failed = ok ? StoreStatus::ok : Failure(database);
    sqlite3_close_v2(database);

    // Asked again: a step ended early can look like the end of a table.
    if (ended || result == SQLITE_INTERRUPT || Cancelled(limits))
    {
        SetReport(report, StoreStatus::cancelled, 0, bytes);
        return StoreStatus::cancelled;
    }
    if (!ok)
    {
        SetReport(report, failed, 0, bytes);
        return failed;
    }
    *catalog = std::move(loaded);
    SetReport(report, StoreStatus::ok, catalog->size(), bytes, saved_unix);
    if (report)
        report->catalog_version = static_cast<unsigned>(version);
    return StoreStatus::ok;
}

// Refused by the system or short of memory: the file may be whole, so no backup takes its place.
static bool Unread(StoreStatus status)
{
    return status == StoreStatus::io_error || status == StoreStatus::too_large ||
           status == StoreStatus::out_of_memory;
}

// A crash left the backup as the last whole list: it takes the file's place.
static void PromoteBackup(const std::string &path)
{
    std::remove(JournalOf(path).c_str()); // before its file: alone it would pass for the backup's
    std::remove(path.c_str());
    (void)std::rename((path + ".bak").c_str(), path.c_str());
}

StoreStatus LoadCatalog(const std::string &path, Catalog *catalog, const StoreLimits &limits,
                        StoreReport *report)
{
    const StoreStatus primary = LoadCatalogFile(path, catalog, limits, report);
    if (primary == StoreStatus::ok && limits.remove_backup)
        RemoveBackup(path); // left by a kill just after a swap
    if (primary == StoreStatus::ok || path.empty() || !catalog)
        return primary;
    // However far it came, the backup takes no saved list's place.
    if (primary == StoreStatus::cancelled || Cancelled(limits))
        return StoreStatus::cancelled;
    if (Unread(primary))
        return primary;

    Catalog recovered;
    StoreReport recovered_report;
    const std::string backup = path + ".bak";
    if (primary == StoreStatus::not_found && !SettleJournal(path, backup))
        return primary;
    if (LoadCatalogFile(backup, &recovered, limits, &recovered_report) != StoreStatus::ok)
    {
        return primary;
    }

    *catalog = std::move(recovered);
    if (report)
        *report = recovered_report;
    PromoteBackup(path);
    return StoreStatus::ok;
}

static StoreStatus InspectCatalogFile(const std::string &path, StoreReport *report,
                                      std::uint64_t *source_id)
{
    SetReport(report, StoreStatus::invalid_argument, 0, 0);
    if (source_id)
        *source_id = 0;
    if (path.empty())
        return StoreStatus::invalid_argument;
    RecoverCatalog(path);
    const std::size_t bytes = FileSize(path);
    if (bytes == std::numeric_limits<std::size_t>::max())
    {
        SetReport(report, StoreStatus::not_found, 0, 0);
        return StoreStatus::not_found;
    }
    sqlite3 *database = nullptr;
    const int result = sqlite3_open_v2(path.c_str(), &database,
                                       SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX, nullptr);
    if (result != SQLITE_OK)
    {
        if (database)
            sqlite3_close_v2(database);
        const StoreStatus status = MapSqlite(result);
        SetReport(report, status, 0, bytes);
        return status;
    }
    sqlite3_busy_timeout(database, 2000);
    sqlite3_stmt *statement = nullptr;
    bool ok = Prepare(database, "PRAGMA user_version", &statement) &&
              sqlite3_step(statement) == SQLITE_ROW;
    const int version = ok ? sqlite3_column_int(statement, 0) : 0;
    sqlite3_finalize(statement);
    if (!ok || version < kOldestSchemaVersion || version > kSchemaVersion)
    {
        const StoreStatus status = ok ? StoreStatus::unsupported_version : Failure(database);
        sqlite3_close_v2(database);
        SetReport(report, status, 0, bytes);
        return status;
    }
    std::uint64_t saved_unix = 0, source = 0;
    statement = nullptr;
    if (Prepare(database, "SELECT value FROM metadata WHERE key='source_id'", &statement) &&
        sqlite3_step(statement) == SQLITE_ROW)
        source = static_cast<std::uint64_t>(sqlite3_column_int64(statement, 0));
    sqlite3_finalize(statement);
    statement = nullptr;
    if (Prepare(database, "SELECT value FROM metadata WHERE key='saved_unix'", &statement) &&
        sqlite3_step(statement) == SQLITE_ROW && sqlite3_column_int64(statement, 0) > 0)
        saved_unix = static_cast<std::uint64_t>(sqlite3_column_int64(statement, 0));
    sqlite3_finalize(statement);
    std::size_t count = 0;
    statement = nullptr;
    ok = Prepare(database, "SELECT count(*) FROM channels", &statement) &&
         sqlite3_step(statement) == SQLITE_ROW;
    if (ok)
        count = static_cast<std::size_t>(sqlite3_column_int64(statement, 0));
    sqlite3_finalize(statement);
    const StoreStatus failed = ok ? StoreStatus::ok : Failure(database);
    sqlite3_close_v2(database);
    if (!ok)
    {
        SetReport(report, failed, 0, bytes);
        return failed;
    }
    SetReport(report, StoreStatus::ok, count, bytes, saved_unix);
    if (report)
        report->catalog_version = static_cast<unsigned>(version);
    if (source_id)
        *source_id = source;
    return StoreStatus::ok;
}

StoreStatus InspectCatalog(const std::string &path, StoreReport *report, std::uint64_t *source_id)
{
    const StoreStatus primary = InspectCatalogFile(path, report, source_id);
    const std::string backup = path + ".bak";
    if (primary == StoreStatus::ok || Unread(primary) || path.empty() || !Exists(backup) ||
        (primary == StoreStatus::not_found && !SettleJournal(path, backup)))
        return primary;
    StoreReport recovered;
    std::uint64_t source = 0;
    if (InspectCatalogFile(backup, &recovered, &source) != StoreStatus::ok)
        return primary;
    PromoteBackup(path);
    if (report)
        *report = recovered;
    if (source_id)
        *source_id = source;
    return StoreStatus::ok;
}

StoreStatus RecordPlaybackResult(const std::string &path, std::uint64_t source_id,
                                 const std::string &channel_id, bool playable, int result)
{
    if (path.empty() || channel_id.empty() || !Fits(channel_id, kDefaultMaxFieldBytes))
        return StoreStatus::invalid_argument;

    sqlite3 *database = nullptr;
    int sqlite_result = sqlite3_open_v2(
        path.c_str(), &database, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
        nullptr);
    if (sqlite_result != SQLITE_OK)
    {
        if (database)
            sqlite3_close_v2(database);
        return MapSqlite(sqlite_result);
    }
    sqlite3_busy_timeout(database, 2000);

    sqlite3_stmt *statement = nullptr;
    const std::time_t now = std::time(nullptr);
    bool ok =
        CreatePlaybackSchema(database) &&
        Prepare(database,
                "INSERT OR REPLACE INTO playback_results("
                "source_id,channel_id,playable,result,checked_unix) VALUES(?,?,?,?,?)",
                &statement) &&
        sqlite3_bind_int64(statement, 1, static_cast<sqlite3_int64>(source_id)) == SQLITE_OK &&
        BindText(statement, 2, channel_id) &&
        sqlite3_bind_int(statement, 3, playable ? 1 : 0) == SQLITE_OK &&
        sqlite3_bind_int(statement, 4, result) == SQLITE_OK &&
        sqlite3_bind_int64(statement, 5, now > 0 ? static_cast<sqlite3_int64>(now) : 0) ==
            SQLITE_OK &&
        sqlite3_step(statement) == SQLITE_DONE;
    sqlite_result = ok ? SQLITE_OK : sqlite3_errcode(database);
    sqlite3_finalize(statement);
    sqlite3_close_v2(database);
    return ok ? StoreStatus::ok : MapSqlite(sqlite_result);
}

namespace
{
// `take` gets each saved row of the source: channel, playable, result, checked.
template <class Take>
StoreStatus EachPlaybackResult(const std::string &path, std::uint64_t source_id,
                               const StoreLimits &limits, Take take)
{
    if (path.empty())
        return StoreStatus::invalid_argument;
    const std::size_t bytes = FileSize(path);
    if (bytes == std::numeric_limits<std::size_t>::max())
        return StoreStatus::not_found;
    if (bytes > limits.max_file_bytes)
        return StoreStatus::too_large;

    sqlite3 *database = nullptr;
    int sqlite_result = sqlite3_open_v2(path.c_str(), &database,
                                        SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, nullptr);
    if (sqlite_result != SQLITE_OK)
    {
        if (database)
            sqlite3_close_v2(database);
        return MapSqlite(sqlite_result);
    }
    sqlite3_busy_timeout(database, 2000);

    sqlite3_stmt *statement = nullptr;
    bool ok = Prepare(database, "PRAGMA user_version", &statement) &&
              sqlite3_step(statement) == SQLITE_ROW &&
              sqlite3_column_int(statement, 0) == kPlaybackSchemaVersion;
    sqlite3_finalize(statement);

    statement = nullptr;
    ok = ok &&
         Prepare(database,
                 "SELECT channel_id,playable,result,checked_unix FROM playback_results "
                 "WHERE source_id=?",
                 &statement) &&
         sqlite3_bind_int64(statement, 1, static_cast<sqlite3_int64>(source_id)) == SQLITE_OK;
    int step = SQLITE_DONE;
    while (ok && (step = sqlite3_step(statement)) == SQLITE_ROW)
    {
        const sqlite3_int64 checked = sqlite3_column_int64(statement, 3);
        take(ColumnText(statement, 0), sqlite3_column_int(statement, 1) != 0,
             sqlite3_column_int(statement, 2),
             checked > 0 ? static_cast<std::uint64_t>(checked) : 0);
    }
    ok = ok && step == SQLITE_DONE;
    sqlite_result = ok ? SQLITE_OK : sqlite3_errcode(database);
    sqlite3_finalize(statement);
    sqlite3_close_v2(database);
    return ok ? StoreStatus::ok : MapSqlite(sqlite_result);
}
} // namespace

StoreStatus LoadPlaybackResults(const std::string &path, std::uint64_t source_id, Catalog *catalog,
                                const StoreLimits &limits)
{
    if (!catalog || catalog->source_id != source_id)
        return StoreStatus::invalid_argument;
    // The catalog knows where each of its channels is: only the channels
    // someone has played are looked up.
    return EachPlaybackResult(
        path, source_id, limits,
        [catalog](std::string_view channel, bool playable, int result, std::uint64_t checked)
        {
            if (const std::size_t index = catalog->Find(channel); index != Catalog::npos)
                catalog->SetPlayback(index,
                                     playable ? PlaybackStatus::playable : PlaybackStatus::failed,
                                     result, checked);
        });
}

StoreStatus ReadPlaybackResults(const std::string &path, std::uint64_t source_id,
                                std::vector<PlaybackResult> *results, const StoreLimits &limits)
{
    if (!results)
        return StoreStatus::invalid_argument;
    results->clear();
    return EachPlaybackResult(
        path, source_id, limits,
        [results](std::string_view channel, bool playable, int result, std::uint64_t checked)
        { results->push_back({std::string(channel), playable, result, checked}); });
}

} // namespace iptv
