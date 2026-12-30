// ProsperoTV - The library as 01.000.140 opens and edits it, for downgrade tests.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <sqlite3.h>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <string>

// The SQL of opengl-ui/src/tv/library.cpp at 7b9e2de (01.000.140), checked unchanged at
// aefae84; macros renamed.
// Xtream data follows the account, not its address; other kinds still reset on a new URL.
#define R140_CREDENTIALS_CHANGED                                                                   \
    "OLD.kind<>NEW.kind OR OLD.username<>NEW.username OR OLD.password<>NEW.password"
#define R140_ADDRESS_CHANGED " OR (NEW.kind<>2 AND OLD.url<>NEW.url)"
#define R140_MAC_CHANGED " OR OLD.mac<>NEW.mac"
#define R140_ACCOUNT_TRIGGER                                                                       \
    "account_source_changed AFTER UPDATE OF kind,url,username,password ON sources "                \
    "WHEN " R140_CREDENTIALS_CHANGED R140_ADDRESS_CHANGED                                          \
    " BEGIN DELETE FROM account_info WHERE source=OLD.id; END;"
#define R140_TIMING_TRIGGER                                                                        \
    "timing_source_changed AFTER UPDATE OF kind,url,username,password,mac ON sources "             \
    "WHEN " R140_CREDENTIALS_CHANGED R140_MAC_CHANGED R140_ADDRESS_CHANGED                         \
    " BEGIN DELETE FROM guide_timing WHERE source=OLD.id; END;"
#define R140_GUIDE_TRIGGER                                                                         \
    "guide_source_changed AFTER UPDATE OF kind,url,username,password,mac ON sources "              \
    "WHEN " R140_CREDENTIALS_CHANGED R140_MAC_CHANGED R140_ADDRESS_CHANGED                         \
    " BEGIN DELETE FROM source_guide WHERE source=OLD.id;"                                         \
    " DELETE FROM guide_mapping WHERE source=OLD.id; END;"
#define R140_RESUME_TRIGGER                                                                        \
    "resume_source_changed AFTER UPDATE ON sources WHEN " R140_CREDENTIALS_CHANGED                 \
        R140_MAC_CHANGED R140_ADDRESS_CHANGED                                                      \
    " BEGIN DELETE FROM resume_items WHERE source=OLD.id; END;"
// Marks the identity for reconcile_identities, which keeps the old fingerprint until then.
#define R140_IDENTITY_TRIGGER                                                                      \
    "identity_source_changed AFTER UPDATE OF kind,url,username,password,mac ON sources "           \
    "WHEN " R140_CREDENTIALS_CHANGED R140_MAC_CHANGED R140_ADDRESS_CHANGED                         \
    " BEGIN UPDATE source_identity SET stale=1 WHERE source=OLD.id; END;"

namespace release140
{
inline constexpr const char *kSchema =
    "PRAGMA foreign_keys=ON; BEGIN;"
    "CREATE TABLE IF NOT EXISTS channel_history (source INTEGER NOT NULL, channel TEXT NOT "
    "NULL, first_seen INTEGER NOT NULL, watches INTEGER NOT NULL DEFAULT 0, PRIMARY "
    "KEY(source,channel));"
    "CREATE TABLE IF NOT EXISTS sources (id INTEGER PRIMARY KEY,kind INTEGER NOT NULL,"
    "name TEXT NOT NULL,url TEXT NOT NULL,username TEXT NOT NULL,password TEXT NOT NULL,"
    "mac TEXT NOT NULL,schedule INTEGER NOT NULL CHECK(schedule BETWEEN 0 AND 2));"
    "CREATE TABLE IF NOT EXISTS source_id_sequence (singleton INTEGER PRIMARY KEY "
    "CHECK(singleton=1),last_id INTEGER NOT NULL CHECK(last_id>=4));"
    "INSERT OR IGNORE INTO source_id_sequence SELECT 1,MAX(4,COALESCE(MAX(id),4)) FROM sources;"
    "CREATE TRIGGER IF NOT EXISTS source_id_inserted AFTER INSERT ON sources "
    "WHEN NEW.id>4 BEGIN UPDATE source_id_sequence SET last_id=NEW.id "
    "WHERE singleton=1 AND last_id<NEW.id; END;"
    "CREATE TABLE IF NOT EXISTS source_extra_headers (source INTEGER PRIMARY KEY REFERENCES "
    "sources(id)"
    " ON DELETE CASCADE,headers TEXT NOT NULL);"
    "CREATE TABLE IF NOT EXISTS source_http (source INTEGER PRIMARY KEY REFERENCES sources(id)"
    " ON DELETE CASCADE,user_agent TEXT NOT NULL,referrer TEXT NOT NULL);"
    "CREATE TABLE IF NOT EXISTS source_hosts (source INTEGER NOT NULL REFERENCES sources(id) "
    "ON DELETE CASCADE,url TEXT NOT NULL,position INTEGER NOT NULL,enabled INTEGER NOT NULL "
    "DEFAULT 1 CHECK(enabled IN(0,1)),flags INTEGER NOT NULL DEFAULT 0,health INTEGER NOT NULL "
    "DEFAULT 0 CHECK(health BETWEEN 0 AND 2),last_ok INTEGER NOT NULL DEFAULT 0,last_fail "
    "INTEGER NOT NULL DEFAULT 0,last_error TEXT NOT NULL DEFAULT '',failures INTEGER NOT NULL "
    "DEFAULT 0,PRIMARY KEY(source,url));"
    "CREATE TABLE IF NOT EXISTS source_identity (source INTEGER PRIMARY KEY REFERENCES "
    "sources(id) ON DELETE CASCADE,fingerprint TEXT NOT NULL,stale INTEGER NOT NULL DEFAULT 0);"
    "CREATE TRIGGER IF NOT EXISTS " R140_IDENTITY_TRIGGER
    // Repairs what an older build left: a reset slot, a new or reused primary address.
    "DELETE FROM source_hosts WHERE source IN (SELECT id FROM sources WHERE url='');"
    "INSERT OR IGNORE INTO source_hosts(source,url,position,enabled) SELECT id,url,(SELECT "
    "IFNULL(MIN(h.position),0)-1 FROM source_hosts h WHERE h.source=sources.id),1 FROM sources "
    "WHERE url<>'';"
    "UPDATE source_hosts SET position=(SELECT MIN(h.position)-1 FROM source_hosts h WHERE "
    "h.source=source_hosts.source),enabled=1,flags=flags&~2 WHERE EXISTS(SELECT 1 FROM "
    "sources s WHERE s.id=source_hosts.source AND s.url=source_hosts.url) AND (enabled=0 OR "
    "flags&2 OR EXISTS(SELECT 1 FROM source_hosts h WHERE h.source=source_hosts.source AND "
    "h.enabled=1 AND h.flags&2=0 AND h.position<source_hosts.position));"
    // Only Xtream keeps other addresses.
    "DELETE FROM source_hosts WHERE NOT EXISTS(SELECT 1 FROM sources s WHERE "
    "s.id=source_hosts.source AND (s.kind=2 OR s.url=source_hosts.url));"
    "CREATE TABLE IF NOT EXISTS account_info (source INTEGER PRIMARY KEY REFERENCES sources(id)"
    " ON DELETE CASCADE,expires INTEGER NOT NULL,connections INTEGER NOT NULL,checked INTEGER "
    "NOT NULL);"
    "CREATE TRIGGER IF NOT EXISTS " R140_ACCOUNT_TRIGGER
    "CREATE TABLE IF NOT EXISTS guide_timing (source INTEGER PRIMARY KEY REFERENCES "
    "sources(id) ON DELETE CASCADE,guide_minutes INTEGER NOT NULL CHECK(guide_minutes BETWEEN "
    "-720 AND 720),catchup_minutes INTEGER NOT NULL CHECK(catchup_minutes BETWEEN -720 AND "
    "720));"
    "CREATE TRIGGER IF NOT EXISTS " R140_TIMING_TRIGGER
    "CREATE TABLE IF NOT EXISTS source_guide (source INTEGER PRIMARY KEY REFERENCES "
    "sources(id) "
    "ON DELETE CASCADE,url TEXT NOT NULL);"
    "CREATE TABLE IF NOT EXISTS guide_mapping (source INTEGER REFERENCES sources(id) ON DELETE "
    "CASCADE,channel TEXT NOT NULL,guide_id TEXT NOT NULL,PRIMARY KEY(source,channel));"
    "CREATE TRIGGER IF NOT EXISTS " R140_GUIDE_TRIGGER
    "CREATE TRIGGER IF NOT EXISTS history_source_removed AFTER DELETE ON sources BEGIN "
    "DELETE FROM channel_history WHERE source=OLD.id; END;"
    "CREATE TABLE IF NOT EXISTS selection (singleton INTEGER PRIMARY KEY CHECK(singleton=1),"
    "source INTEGER REFERENCES sources(id) ON DELETE SET NULL);"
    "CREATE TABLE IF NOT EXISTS last_channel (singleton INTEGER PRIMARY KEY CHECK(singleton=1),"
    "source INTEGER REFERENCES sources(id) ON DELETE SET NULL,channel TEXT NOT NULL);"
    "CREATE TABLE IF NOT EXISTS hidden_categories (source TEXT NOT NULL,category TEXT NOT NULL,"
    "PRIMARY KEY(source,category));"
    "CREATE TABLE IF NOT EXISTS channel_names (source TEXT NOT NULL,channel TEXT NOT NULL,"
    "name TEXT NOT NULL,PRIMARY KEY(source,channel));"
    "CREATE TABLE IF NOT EXISTS channel_order (source TEXT NOT NULL,favorites INTEGER NOT NULL,"
    "channel TEXT NOT NULL,position INTEGER NOT NULL,PRIMARY KEY(source,favorites,channel));"
    "CREATE TABLE IF NOT EXISTS hidden_channels (source TEXT NOT NULL,channel TEXT NOT NULL,"
    "PRIMARY KEY(source,channel));"
    "CREATE TABLE IF NOT EXISTS category_rules (source TEXT NOT NULL,category TEXT NOT NULL,"
    "rule INTEGER NOT NULL CHECK(rule IN(1,2)),PRIMARY KEY(source,category));"
    "CREATE TABLE IF NOT EXISTS playback_progress (channel TEXT PRIMARY KEY,"
    "position INTEGER NOT NULL CHECK(position>=0),duration INTEGER NOT NULL "
    "CHECK(duration>=0));"
    // The historical series column holds the series ID or movie ID, scoped by kind.
    "CREATE TABLE IF NOT EXISTS series_tracks ("
    "source INTEGER NOT NULL REFERENCES sources(id) ON DELETE CASCADE,"
    "fingerprint TEXT NOT NULL,series TEXT NOT NULL,kind INTEGER NOT NULL,"
    "language TEXT NOT NULL,title TEXT NOT NULL,flags INTEGER NOT NULL,number INTEGER NOT NULL,"
    "PRIMARY KEY(source,fingerprint,series,kind));"
    // Replace the single-address trigger from earlier track preference builds.
    "DROP TRIGGER IF EXISTS tracks_source_changed;"
    "CREATE TRIGGER IF NOT EXISTS series_tracks_source_changed AFTER UPDATE ON sources "
    "WHEN " R140_CREDENTIALS_CHANGED R140_MAC_CHANGED R140_ADDRESS_CHANGED
    " BEGIN DELETE FROM series_tracks WHERE source=OLD.id; END;"
    "CREATE TABLE IF NOT EXISTS resume_items (channel TEXT PRIMARY KEY,"
    "source INTEGER NOT NULL REFERENCES sources(id) ON DELETE CASCADE,fingerprint TEXT NOT "
    "NULL,"
    "updated INTEGER NOT NULL,name TEXT NOT NULL,url TEXT NOT NULL,logo TEXT NOT NULL,"
    "category TEXT NOT NULL,adult INTEGER NOT NULL,series TEXT NOT NULL,agent TEXT NOT NULL,"
    "referrer TEXT NOT NULL,tvg_id TEXT NOT NULL,url1 TEXT NOT NULL,url2 TEXT NOT NULL,"
    "url3 TEXT NOT NULL,group1 TEXT NOT NULL,group2 TEXT NOT NULL,group3 TEXT NOT NULL,"
    "group4 TEXT NOT NULL);"
    "CREATE TRIGGER IF NOT EXISTS " R140_RESUME_TRIGGER
    "CREATE TABLE IF NOT EXISTS folders (name TEXT PRIMARY KEY);"
    "CREATE TABLE IF NOT EXISTS folder_channels (folder TEXT NOT NULL REFERENCES folders(name)"
    " ON DELETE CASCADE ON UPDATE CASCADE,channel TEXT NOT NULL,PRIMARY KEY(folder,channel));"
    "COMMIT;";
inline constexpr const char *kMigrateV1 =
    "BEGIN IMMEDIATE;"
    "DROP TRIGGER IF EXISTS account_source_changed;"
    "CREATE TRIGGER " R140_ACCOUNT_TRIGGER "DROP TRIGGER IF EXISTS timing_source_changed;"
    "CREATE TRIGGER " R140_TIMING_TRIGGER "DROP TRIGGER IF EXISTS guide_source_changed;"
    "CREATE TRIGGER " R140_GUIDE_TRIGGER "DROP TRIGGER IF EXISTS resume_source_changed;"
    "CREATE TRIGGER " R140_RESUME_TRIGGER "PRAGMA user_version=1;"
    "COMMIT;";

// The statements that release's Library writes with, in order.
inline constexpr const char *kSaveSource =
    "INSERT INTO sources VALUES(?1,?2,?3,?4,?5,?6,?7,?8)"
    " ON CONFLICT(id) DO UPDATE SET kind=excluded.kind,name=excluded.name,url=excluded.url,"
    "username=excluded.username,password=excluded.password,mac=excluded.mac,schedule=excluded."
    "schedule";
inline constexpr const char *kSaveHttp =
    "INSERT INTO source_http VALUES(?1,?2,?3) ON CONFLICT(source) "
    "DO UPDATE SET user_agent=excluded.user_agent,referrer=excluded.referrer";
inline constexpr const char *kSaveHeaders =
    "INSERT INTO source_extra_headers VALUES(?1,?2) ON CONFLICT(source) "
    "DO UPDATE SET headers=excluded.headers";
inline constexpr const char *kSeedIdentity =
    "INSERT OR REPLACE INTO source_identity VALUES(?1,?2,0)";
inline constexpr const char *kPutHost =
    "INSERT INTO source_hosts VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10)";
inline constexpr const char *kPrimary = "UPDATE sources SET url=?2 WHERE id=?1 AND url<>?2";
inline constexpr const char *kRemove = "DELETE FROM sources WHERE id=?1";
inline constexpr const char *kSources =
    "SELECT id,kind,name,url,username,password,mac,schedule FROM sources ORDER BY id";

// A connection as that release holds one: its open script, then migrate_v1.
class Library
{
  public:
    explicit Library(const std::string &path)
    {
        if (sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
                            nullptr) != SQLITE_OK ||
            sqlite3_exec(db_, kSchema, nullptr, nullptr, nullptr) != SQLITE_OK)
            return;
        sqlite3_stmt *version = nullptr;
        int value = -1;
        if (sqlite3_prepare_v2(db_, "PRAGMA user_version", -1, &version, nullptr) == SQLITE_OK &&
            sqlite3_step(version) == SQLITE_ROW)
            value = sqlite3_column_int(version, 0);
        sqlite3_finalize(version);
        ok_ = value >= 1 ||
              (value == 0 && sqlite3_exec(db_, kMigrateV1, nullptr, nullptr, nullptr) == SQLITE_OK);
    }
    ~Library()
    {
        sqlite3_close(db_);
    }
    Library(const Library &) = delete;
    Library &operator=(const Library &) = delete;
    bool ok() const
    {
        return ok_;
    }
    // save_source's writes for one row; a new row also gets its identity.
    bool save(std::int64_t id, int kind, const std::string &name, const std::string &url,
              const std::string &username = {}, const std::string &password = {},
              const std::string &mac = {}, std::uint64_t fingerprint = 0)
    {
        if (!exec("BEGIN IMMEDIATE"))
            return false;
        bool done = run(kSaveSource, {std::to_string(id), std::to_string(kind), name, url, username,
                                      password, mac, "0"});
        done = done && run(kSaveHttp, {std::to_string(id), "", ""}) &&
               run(kSaveHeaders, {std::to_string(id), ""});
        if (done && fingerprint)
            done = run(kSeedIdentity, {std::to_string(id), std::to_string(fingerprint)});
        return exec(done ? "COMMIT" : "ROLLBACK") && done;
    }
    // save_hosts for an Xtream account: the new list, then the primary (no trigger on kind 2).
    bool move_primary(std::int64_t id, const std::string &first, const std::string &second)
    {
        if (!exec("BEGIN IMMEDIATE"))
            return false;
        bool done = run("DELETE FROM source_hosts WHERE source=?1", {std::to_string(id)});
        std::int64_t position = 0;
        for (const auto *url : {&first, &second})
            done = done && run(kPutHost, {std::to_string(id), *url, std::to_string(position++), "1",
                                          "0", "0", "0", "0", "", "0"});
        done = done && run(kPrimary, {std::to_string(id), first});
        return exec(done ? "COMMIT" : "ROLLBACK") && done;
    }
    bool remove(std::int64_t id)
    {
        return run(kRemove, {std::to_string(id)});
    }
    // The rows its sources() reads, in its order.
    std::string ids()
    {
        std::string text;
        sqlite3_stmt *stmt = nullptr;
        if (sqlite3_prepare_v2(db_, kSources, -1, &stmt, nullptr) == SQLITE_OK)
            while (sqlite3_step(stmt) == SQLITE_ROW)
                text += (text.empty() ? "" : ",") + std::to_string(sqlite3_column_int64(stmt, 0));
        sqlite3_finalize(stmt);
        return text;
    }
    bool exec(const char *sql)
    {
        return db_ != nullptr && sqlite3_exec(db_, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
    }

  private:
    // Digits bind as integers and the rest as text, as that release binds them.
    bool run(const char *sql, std::initializer_list<std::string> values)
    {
        sqlite3_stmt *stmt = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK)
            return false;
        int at = 1;
        for (const auto &value : values)
        {
            const bool digits = !value.empty() && value.size() < 19 &&
                                value.find_first_not_of("0123456789") == std::string::npos;
            if (digits)
                sqlite3_bind_int64(stmt, at++, std::strtoll(value.c_str(), nullptr, 10));
            else
                sqlite3_bind_text(stmt, at++, value.c_str(), -1, SQLITE_TRANSIENT);
        }
        const bool done = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        return done;
    }
    sqlite3 *db_ = nullptr;
    bool ok_ = false;
};
} // namespace release140
