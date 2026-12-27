// ProsperoTV - Provider metadata stored beside each on-demand catalog.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/vod.hpp"
#include "iptv_store.h"
#include "tv/diag.hpp"
#include <sqlite3.h>
#include <algorithm>
#include <map>
namespace ptv
{
namespace
{
// One row per title in list order, so a large list is written front to back. A title without
// a row has only its list picture for a poster, and a NULL poster is that picture. Files from
// before hold vod_details, keyed by id, with every title in full.
constexpr const char *kCreateDetails =
    "CREATE TABLE IF NOT EXISTS vod_title_details(position INTEGER PRIMARY KEY,id TEXT,plot TEXT,"
    "cast_names TEXT,genre TEXT,year TEXT,rating TEXT,poster TEXT,complete INTEGER)";
constexpr const char *kInsertDetails =
    "INSERT OR REPLACE INTO vod_title_details VALUES(?9,?1,?2,?3,?4,?5,?6,?7,?8)";
constexpr const char *kInsertOldDetails =
    "INSERT OR REPLACE INTO vod_details VALUES(?1,?2,?3,?4,?5,?6,?7,?8)";

bool execute(sqlite3 *db, const char *sql)
{
    return sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
}
bool prepare(sqlite3 *db, const char *sql, sqlite3_stmt **stmt)
{
    return sqlite3_prepare_v2(db, sql, -1, stmt, nullptr) == SQLITE_OK;
}
// The texts must outlive the step that writes them.
bool bind_text(sqlite3_stmt *stmt, int index, std::string_view text)
{
    return sqlite3_bind_text(stmt, index, text.data() ? text.data() : "",
                             static_cast<int>(text.size()), SQLITE_STATIC) == SQLITE_OK;
}
bool insert_details(sqlite3_stmt *stmt, std::string_view id, const VodDetails &item,
                    bool list_picture)
{
    const std::string_view fields[] = {id,        item.plot,   item.cast,  item.genre,
                                       item.year, item.rating, item.poster};
    bool ok = true;
    for (int i = 0; ok && i < 7; ++i)
        ok = i == 6 && list_picture ? sqlite3_bind_null(stmt, 7) == SQLITE_OK
                                    : bind_text(stmt, i + 1, fields[i]);
    ok = ok && sqlite3_bind_int(stmt, 8, item.complete ? 1 : 0) == SQLITE_OK &&
         sqlite3_step(stmt) == SQLITE_DONE;
    return sqlite3_reset(stmt) == SQLITE_OK && ok;
}
bool write_details(sqlite3 *db, const iptv::Catalog &catalog, const VodMetadata &metadata,
                   const iptv::StoreWatch &watch)
{
    static const VodDetails none;
    sqlite3_stmt *stmt = nullptr;
    bool ok = execute(db, kCreateDetails) && prepare(db, kInsertDetails, &stmt);
    std::string id;
    for (std::size_t at = 0; ok && at < catalog.size(); ++at)
    {
        if (watch.cancelled()) // most titles have no row, and never reach SQLite
        {
            ok = false;
            break;
        }
        const auto title = catalog[at];
        const auto found = metadata.find(id.assign(title.id));
        const auto &item = found == metadata.end() ? none : found->second;
        const bool list_picture = item.poster == title.tvg_logo;
        if (list_picture && !item.complete && item.plot.empty() && item.cast.empty() &&
            item.genre.empty() && item.year.empty() && item.rating.empty())
            continue;
        ok = sqlite3_bind_int64(stmt, 9, static_cast<sqlite3_int64>(at)) == SQLITE_OK &&
             insert_details(stmt, title.id, item, list_picture);
    }
    sqlite3_finalize(stmt);
    return ok;
}
bool write_summary(sqlite3 *db, const VodSummary &summary)
{
    sqlite3_stmt *stmt = nullptr;
    bool ok = execute(db, "CREATE TABLE vod_summary(category TEXT PRIMARY KEY,titles INTEGER,"
                          "adult INTEGER)") &&
              prepare(db, "INSERT INTO vod_summary VALUES(?1,?2,?3)", &stmt);
    for (const auto &category : summary.categories)
    {
        if (!ok)
            break;
        ok = bind_text(stmt, 1, category.name) &&
             sqlite3_bind_int(stmt, 2, static_cast<int>(category.titles)) == SQLITE_OK &&
             sqlite3_bind_int(stmt, 3, static_cast<int>(category.adult)) == SQLITE_OK &&
             sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_reset(stmt);
    }
    sqlite3_finalize(stmt);
    return ok;
}
// Where the saved list holds a title, looked for at `expected` first; -1 when it does not.
bool saved_position(sqlite3 *db, const std::string &id, std::size_t expected,
                    sqlite3_int64 *position)
{
    *position = -1;
    for (const char *sql : {"SELECT position FROM channels WHERE id=?1 AND position=?2",
                            "SELECT position FROM channels WHERE id=?1 AND ?2 IS NOT NULL"})
    {
        sqlite3_stmt *stmt = nullptr;
        int step = SQLITE_ERROR;
        if (prepare(db, sql, &stmt) && bind_text(stmt, 1, id) &&
            sqlite3_bind_int64(stmt, 2, static_cast<sqlite3_int64>(expected)) == SQLITE_OK)
            step = sqlite3_step(stmt);
        if (step == SQLITE_ROW)
            *position = sqlite3_column_int64(stmt, 0);
        sqlite3_finalize(stmt);
        if (step != SQLITE_DONE)
            return step == SQLITE_ROW;
    }
    return true;
}
// Whether only the table from before is there: it then stays, as its other titles are nowhere
// else.
bool old_details_only(sqlite3 *db, bool *old)
{
    sqlite3_stmt *stmt = nullptr;
    const bool ok = prepare(db,
                            "SELECT count(*)=1 AND max(name)='vod_details' FROM sqlite_master "
                            "WHERE type='table' AND name IN('vod_details','vod_title_details')",
                            &stmt) &&
                    sqlite3_step(stmt) == SQLITE_ROW;
    *old = ok && sqlite3_column_int(stmt, 0) == 1;
    sqlite3_finalize(stmt);
    return ok;
}
} // namespace
std::vector<std::string> vod_genres(std::string_view value)
{
    std::vector<std::string> out;
    while (!value.empty() && out.size() < 32)
    {
        auto end = value.find_first_of(",/;|");
        auto part = value.substr(0, end);
        while (!part.empty() && part.front() == ' ')
            part.remove_prefix(1);
        while (!part.empty() && part.back() == ' ')
            part.remove_suffix(1);
        if (!part.empty() && std::find(out.begin(), out.end(), part) == out.end())
            out.emplace_back(part);
        if (end == std::string_view::npos)
            break;
        value.remove_prefix(end + 1);
    }
    return out;
}
bool save_vod_metadata(const std::string &path, const VodMetadata &metadata, std::size_t position,
                       const iptv::StoreControl *control)
{
    sqlite3 *db = nullptr;
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK)
    {
        sqlite3_close(db);
        return false;
    }
    const iptv::StoreWatch watch{control};
    watch.attach(db);
    bool old = false;
    unsigned absent = 0;
    sqlite3_stmt *stmt = nullptr;
    bool ok = execute(db, "BEGIN IMMEDIATE") && old_details_only(db, &old) &&
              (old || execute(db, kCreateDetails)) &&
              prepare(db, old ? kInsertOldDetails : kInsertDetails, &stmt);
    for (const auto &[id, item] : metadata)
    {
        ok = ok && !watch.cancelled(); // SQLite asks within one statement only
        if (!ok)
            break;
        sqlite3_int64 at = -1;
        ok =
            saved_position(db, id, item.place == VodDetails::kNoPlace ? position : item.place, &at);
        if (ok && at < 0)
        {
            ++absent;
            continue;
        }
        ok = ok && (old || sqlite3_bind_int64(stmt, 9, at) == SQLITE_OK) &&
             insert_details(stmt, id, item, false);
    }
    sqlite3_finalize(stmt);
    ok = ok && !watch.cancelled() && execute(db, "COMMIT");
    sqlite3_progress_handler(db, 0, nullptr, nullptr);
    if (!ok)
    {
        diag::event("on-demand details not saved: SQLite error %d", sqlite3_extended_errcode(db));
        execute(db, "ROLLBACK");
    }
    else if (absent)
        diag::event("on-demand details not saved: %u titles are not in the saved list", absent);
    sqlite3_close(db);
    return ok;
}
bool save_vod_list(const std::string &path, const iptv::Catalog &catalog,
                   const VodMetadata &metadata, const VodSummary &summary,
                   const iptv::StoreControl *control, iptv::StoreReport *report,
                   const std::function<bool()> &before_swap)
{
    struct Extra
    {
        const iptv::Catalog &catalog;
        const VodMetadata &metadata;
        const VodSummary &summary;
        const std::function<bool()> &before_swap;
        iptv::StoreWatch watch;
    } extra{catalog, metadata, summary, before_swap, {control}};
    return iptv::SaveCatalog(path, catalog, {.allow_empty = true, .control = control}, report,
                             {[](sqlite3 *db, void *context)
                              {
                                  const auto &self = *static_cast<const Extra *>(context);
                                  return write_details(db, self.catalog, self.metadata,
                                                       self.watch) &&
                                         write_summary(db, self.summary);
                              },
                              &extra,
                              [](void *context)
                              {
                                  const auto &self = *static_cast<const Extra *>(context);
                                  return !self.before_swap || self.before_swap();
                              }}) == iptv::StoreStatus::ok;
}
VodSummary vod_summary(const iptv::Catalog &catalog, std::uint64_t saved_unix)
{
    VodSummary summary;
    summary.valid = true;
    summary.saved_unix = saved_unix;
    summary.source_id = catalog.source_id;
    summary.titles = static_cast<unsigned>(catalog.size());
    std::map<std::string_view, std::size_t> at;
    for (std::size_t i = 0; i < catalog.size(); ++i)
    {
        const auto item = catalog[i];
        auto found = at.find(item.group_title);
        if (found == at.end())
        {
            found = at.emplace(item.group_title, summary.categories.size()).first;
            summary.categories.push_back({std::string(item.group_title), 0, 0});
        }
        auto &category = summary.categories[found->second];
        ++category.titles;
        if (item.adult)
            ++category.adult;
    }
    return summary;
}
static VodSummary read_vod_summary(const std::string &path, const iptv::StoreControl *control)
{
    VodSummary summary;
    iptv::RecoverCatalog(path, control);
    sqlite3 *db = nullptr;
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK)
    {
        sqlite3_close(db);
        return summary;
    }
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT key,value FROM metadata", -1, &stmt, nullptr) == SQLITE_OK)
    {
        while (sqlite3_step(stmt) == SQLITE_ROW)
        {
            const auto *key = reinterpret_cast<const char *>(sqlite3_column_text(stmt, 0));
            if (!key)
                continue;
            // The store binds both as 64-bit integers, the source hash through the same cast.
            const auto value = static_cast<std::uint64_t>(sqlite3_column_int64(stmt, 1));
            if (std::string_view(key) == "saved_unix")
                summary.saved_unix = value;
            else if (std::string_view(key) == "source_id")
                summary.source_id = value;
        }
    }
    sqlite3_finalize(stmt);
    stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT category,titles,adult FROM vod_summary", -1, &stmt,
                           nullptr) == SQLITE_OK)
    {
        summary.valid = true;
        while (sqlite3_step(stmt) == SQLITE_ROW && summary.categories.size() < 65536)
        {
            const auto *text = sqlite3_column_text(stmt, 0);
            const int count = sqlite3_column_bytes(stmt, 0);
            if (!text || count > 1024)
                continue;
            VodSummary::Category category{
                std::string(reinterpret_cast<const char *>(text), static_cast<std::size_t>(count)),
                static_cast<unsigned>(std::max(0, sqlite3_column_int(stmt, 1))),
                static_cast<unsigned>(std::max(0, sqlite3_column_int(stmt, 2)))};
            category.adult = std::min(category.adult, category.titles);
            summary.titles += category.titles;
            summary.categories.push_back(std::move(category));
        }
    }
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    return summary;
}
VodSummary load_vod_summary(const std::string &path, const iptv::StoreControl *control)
{
    auto summary = read_vod_summary(path, control);
    // No usable file: InspectCatalog() puts a backup in its place, as reading the list would.
    if (!summary.valid && summary.source_id == 0 && !iptv::StoreWatch{control}.cancelled())
    {
        iptv::StoreReport report;
        if (iptv::InspectCatalog(path, &report) == iptv::StoreStatus::ok)
            summary = read_vod_summary(path, control);
    }
    return summary;
}
VodMetadata load_vod_metadata(const std::string &path, const iptv::Catalog &catalog,
                              const iptv::StoreControl *control)
{
    VodMetadata result;
    sqlite3 *db = nullptr;
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, nullptr) !=
        SQLITE_OK)
    {
        sqlite3_close(db);
        return result;
    }
    const iptv::StoreWatch watch{control};
    watch.attach(db);
    result.reserve(catalog.size());
    sqlite3_limit(db, SQLITE_LIMIT_LENGTH, 16384);
    sqlite3_stmt *stmt = nullptr;
    std::size_t bytes = 0;
    const bool in_order = prepare(db,
                                  "SELECT id,plot,cast_names,genre,year,rating,poster,complete "
                                  "FROM vod_title_details ORDER BY position",
                                  &stmt);
    if (in_order ||
        prepare(db, "SELECT id,plot,cast_names,genre,year,rating,poster,complete FROM vod_details",
                &stmt))
    {
        while (sqlite3_step(stmt) == SQLITE_ROW && result.size() < catalog.size())
        {
            std::string fields[7];
            bool valid = true;
            const int limits[] = {256, 4096, 1024, 256, 4, 16, 4096};
            std::size_t size = 0;
            const bool list_picture = in_order && sqlite3_column_type(stmt, 6) == SQLITE_NULL;
            for (int i = 0; i < 7; ++i)
            {
                const auto *text = sqlite3_column_text(stmt, i);
                const int count = sqlite3_column_bytes(stmt, i);
                if (count > limits[i])
                {
                    valid = false;
                    break;
                }
                if (text)
                    fields[i].assign(reinterpret_cast<const char *>(text), count);
                size += count;
            }
            const auto at = valid ? catalog.Find(fields[0]) : iptv::Catalog::npos;
            if (at == iptv::Catalog::npos)
                continue;
            if (list_picture)
            {
                fields[6] = catalog[at].tvg_logo;
                size += fields[6].size();
            }
            if (size > 32u * 1024u * 1024u - bytes)
                break;
            bytes += size;
            result.emplace(std::move(fields[0]),
                           VodDetails{std::move(fields[1]), std::move(fields[2]),
                                      std::move(fields[3]), std::move(fields[4]),
                                      std::move(fields[5]), std::move(fields[6]),
                                      sqlite3_column_int(stmt, 7) == 1});
        }
    }
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    // The titles without a row.
    for (std::size_t at = 0; in_order && at < catalog.size() && !watch.cancelled(); ++at)
    {
        const auto title = catalog[at];
        if (title.tvg_logo.empty())
            continue;
        const auto size = title.id.size() + title.tvg_logo.size();
        if (size > 32u * 1024u * 1024u - bytes)
            break;
        VodDetails item;
        item.poster = title.tvg_logo;
        if (result.emplace(title.id, std::move(item)).second)
            bytes += size;
    }
    return result;
}
} // namespace ptv
