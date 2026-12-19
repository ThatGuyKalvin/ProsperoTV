// ProsperoTV - The library schema as releases before stored identities wrote it.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Verbatim from 01.000.120: URL-bound triggers and no user_version.
inline constexpr const char *kLegacyLibrarySchema =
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
    "CREATE TABLE IF NOT EXISTS account_info (source INTEGER PRIMARY KEY REFERENCES sources(id)"
    " ON DELETE CASCADE,expires INTEGER NOT NULL,connections INTEGER NOT NULL,checked INTEGER "
    "NOT NULL);"
    "CREATE TRIGGER IF NOT EXISTS account_source_changed AFTER UPDATE OF "
    "kind,url,username,password ON sources "
    "WHEN OLD.kind!=NEW.kind OR OLD.url!=NEW.url OR OLD.username!=NEW.username OR "
    "OLD.password!=NEW.password "
    "BEGIN DELETE FROM account_info WHERE source=OLD.id; END;"
    "CREATE TABLE IF NOT EXISTS guide_timing (source INTEGER PRIMARY KEY REFERENCES "
    "sources(id) ON DELETE CASCADE,guide_minutes INTEGER NOT NULL CHECK(guide_minutes BETWEEN "
    "-720 AND 720),catchup_minutes INTEGER NOT NULL CHECK(catchup_minutes BETWEEN -720 AND "
    "720));"
    "CREATE TRIGGER IF NOT EXISTS timing_source_changed AFTER UPDATE OF "
    "kind,url,username,password,mac ON sources WHEN OLD.kind!=NEW.kind OR OLD.url!=NEW.url OR "
    "OLD.username!=NEW.username OR OLD.password!=NEW.password OR OLD.mac!=NEW.mac BEGIN DELETE "
    "FROM guide_timing WHERE source=OLD.id; END;"
    "CREATE TABLE IF NOT EXISTS source_guide (source INTEGER PRIMARY KEY REFERENCES "
    "sources(id) "
    "ON DELETE CASCADE,url TEXT NOT NULL);"
    "CREATE TABLE IF NOT EXISTS guide_mapping (source INTEGER REFERENCES sources(id) ON DELETE "
    "CASCADE,channel TEXT NOT NULL,guide_id TEXT NOT NULL,PRIMARY KEY(source,channel));"
    "CREATE TRIGGER IF NOT EXISTS guide_source_changed AFTER UPDATE OF "
    "kind,url,username,password,mac "
    "ON sources WHEN OLD.kind!=NEW.kind OR OLD.url!=NEW.url OR OLD.username!=NEW.username OR "
    "OLD.password!=NEW.password OR OLD.mac!=NEW.mac BEGIN DELETE FROM source_guide WHERE "
    "source=OLD.id; "
    "DELETE FROM guide_mapping WHERE source=OLD.id; END;"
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
    "CREATE TABLE IF NOT EXISTS resume_items (channel TEXT PRIMARY KEY,"
    "source INTEGER NOT NULL REFERENCES sources(id) ON DELETE CASCADE,fingerprint TEXT NOT "
    "NULL,"
    "updated INTEGER NOT NULL,name TEXT NOT NULL,url TEXT NOT NULL,logo TEXT NOT NULL,"
    "category TEXT NOT NULL,adult INTEGER NOT NULL,series TEXT NOT NULL,agent TEXT NOT NULL,"
    "referrer TEXT NOT NULL,tvg_id TEXT NOT NULL,url1 TEXT NOT NULL,url2 TEXT NOT NULL,"
    "url3 TEXT NOT NULL,group1 TEXT NOT NULL,group2 TEXT NOT NULL,group3 TEXT NOT NULL,"
    "group4 TEXT NOT NULL);"
    "CREATE TRIGGER IF NOT EXISTS resume_source_changed AFTER UPDATE ON sources "
    "WHEN OLD.kind<>NEW.kind OR OLD.url<>NEW.url OR OLD.username<>NEW.username OR "
    "OLD.password<>NEW.password OR OLD.mac<>NEW.mac BEGIN "
    "DELETE FROM resume_items WHERE source=OLD.id; END;"
    "CREATE TABLE IF NOT EXISTS folders (name TEXT PRIMARY KEY);"
    "CREATE TABLE IF NOT EXISTS folder_channels (folder TEXT NOT NULL REFERENCES folders(name)"
    " ON DELETE CASCADE ON UPDATE CASCADE,channel TEXT NOT NULL,PRIMARY KEY(folder,channel));"
    "COMMIT;";

#include "iptv_source_state.h"
#include "iptv_xtream.h"
#include <sqlite3.h>
#include <cstdint>
#include <memory>
#include <string>

namespace legacy
{
// The fingerprints of the four rows below, by the formulas of that release.
inline std::uint64_t playlist_id()
{
    return iptv::CustomSourceId("https://lists.example.invalid/one.m3u");
}
inline std::uint64_t xtream_id()
{
    return iptv::XtreamSourceId({"http://panel.example.invalid:8080", "viewer", "secret"});
}
inline std::uint64_t portal_id()
{
    return iptv::CustomSourceId("portal\nhttps://portal.example.invalid/c/\n00:1A:79:12:34:56");
}
inline std::uint64_t tuner_id()
{
    return iptv::CustomSourceId("local-tv:4:http://192.0.2.4:");
}

inline bool exec(const std::string &path, const std::string &sql)
{
    sqlite3 *db = nullptr;
    const int opened = sqlite3_open(path.c_str(), &db);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> connection(db, sqlite3_close);
    return opened == SQLITE_OK &&
           sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK;
}

// One integer from a query, or -1.
inline std::int64_t number(const std::string &path, const std::string &sql)
{
    sqlite3 *db = nullptr;
    sqlite3_stmt *stmt = nullptr;
    std::int64_t value = -1;
    if (sqlite3_open(path.c_str(), &db) == SQLITE_OK &&
        sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr) == SQLITE_OK &&
        sqlite3_step(stmt) == SQLITE_ROW)
        value = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    return value;
}

// That release's library: four sources with their records, PIN and kids rules on the account.
inline bool write_library(const std::string &path)
{
    std::string sql = kLegacyLibrarySchema;
    sql +=
        "INSERT INTO sources VALUES(1,0,'No source','','','','',0),"
        "(2,1,'Custom playlist','https://lists.example.invalid/one.m3u','','','',0),"
        "(3,2,'Xtream Codes account','http://panel.example.invalid:8080','viewer','secret','',0),"
        "(4,3,'MAC-code portal','https://portal.example.invalid/c/','','','00:1A:79:12:34:56',0),"
        "(5,4,'HDHomeRun #5','http://192.0.2.4','','','',0);"
        "INSERT INTO account_info VALUES(3,1900000000,2,1800000000);";
    const std::pair<int, std::uint64_t> rows[] = {
        {2, playlist_id()}, {3, xtream_id()}, {4, portal_id()}, {5, tuner_id()}};
    for (const auto &[id, fingerprint] : rows)
    {
        const auto row = std::to_string(id), key = std::to_string(fingerprint);
        const auto channel = "'vod:" + key + ":0:" + row + "'";
        sql += "INSERT INTO guide_timing VALUES(" + row +
               ",60,-30);"
               "INSERT INTO source_guide VALUES(" +
               row + ",'https://guide.example.invalid/" + row +
               ".xml');"
               "INSERT INTO guide_mapping VALUES(" +
               row + ",'channel-" + row + "','guide-" + row +
               "');"
               "INSERT INTO playback_progress VALUES(" +
               channel +
               ",600000000,3600000000);"
               "INSERT INTO resume_items VALUES(" +
               channel + "," + row + ",'" + key + "',100,'Title " + row +
               "','https://media.example.invalid/" + row +
               ".mp4','','Films',0,'','','','','','','','','','','');"
               "INSERT INTO hidden_categories VALUES('" +
               key + "','Hidden');";
    }
    const auto xtream = std::to_string(xtream_id());
    sql += "INSERT INTO category_rules VALUES('" + xtream + "','Locked',1),('" + xtream +
           "','Kids',2);";
    return exec(path, sql);
}
} // namespace legacy
