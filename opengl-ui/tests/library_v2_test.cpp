// ProsperoTV - Library v2: additive tables that an older build opens, edits and cleans.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/library.hpp"
#include "legacy_library.hpp"
#include "library_140.hpp"
#include "iptv_source_state.h"
#include "iptv_xtream.h"

#include <gtest/gtest.h>
#include <sqlite3.h>
#include <sys/wait.h>
#include <unistd.h>
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace
{
constexpr char kPanel[] = "http://panel.example.invalid:8080";
constexpr char kBackup[] = "http://backup.example.invalid:8080";

class LibraryV2 : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        char pattern[] = "/tmp/prosperotv-library-v2-XXXXXX";
        const char *created = mkdtemp(pattern);
        ASSERT_NE(created, nullptr);
        directory = created;
        path = directory + "/prosperotv-library.sqlite3";
    }
    void TearDown() override
    {
        std::filesystem::remove_all(directory);
    }
    std::int64_t number(const std::string &sql) const
    {
        return legacy::number(path, sql);
    }
    bool exec(const std::string &sql) const
    {
        return legacy::exec(path, sql);
    }
    std::string text(const std::string &sql) const
    {
        sqlite3 *db = nullptr;
        sqlite3_stmt *stmt = nullptr;
        std::string value;
        if (sqlite3_open(path.c_str(), &db) == SQLITE_OK &&
            sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr) == SQLITE_OK &&
            sqlite3_step(stmt) == SQLITE_ROW && sqlite3_column_text(stmt, 0) != nullptr)
            value = reinterpret_cast<const char *>(sqlite3_column_text(stmt, 0));
        sqlite3_finalize(stmt);
        sqlite3_close(db);
        return value;
    }
    // A library as 01.000.140 leaves it: its schema, the four slots and a playlist row 5.
    void write_release_140()
    {
        release140::Library old(path);
        ASSERT_TRUE(old.ok());
        ASSERT_TRUE(old.save(1, 0, "No source", ""));
        ASSERT_TRUE(old.save(2, 1, "Custom playlist", "https://lists.example.invalid/one.m3u", {},
                             {}, {}, legacy::playlist_id()));
        ASSERT_TRUE(old.save(3, 2, "Xtream Codes account", kPanel, "viewer", "secret", {},
                             legacy::xtream_id()));
        ASSERT_TRUE(old.save(4, 3, "MAC-code portal", ""));
        ASSERT_TRUE(old.save(5, 1, "Playlist #5", "https://lists.example.invalid/five.m3u", {}, {},
                             {}, iptv::CustomSourceId("https://lists.example.invalid/five.m3u")));
        ASSERT_TRUE(old.exec("INSERT INTO account_info VALUES(3,1900000000,2,1800000000)"));
        EXPECT_EQ(number("PRAGMA user_version"), 1);
    }
    // One choice of each kind and a try for the row.
    void choose(std::int64_t source)
    {
        const auto row = std::to_string(source);
        ASSERT_TRUE(exec("INSERT INTO version_choice VALUES('vod:" + row + ":1:9',1," + row +
                         ",100);INSERT INTO copy_choice VALUES(" + row + "00,'GB'," + row +
                         ",'live:" + row + "',100);INSERT INTO store_migration VALUES(" + row +
                         ",-7,'movies',2,100);UPDATE source_prefs SET outcome=1,outcome_unix=100,"
                         "ok_unix=100 WHERE source=" +
                         row));
    }
    std::int64_t choices(std::int64_t source) const
    {
        const auto row = std::to_string(source);
        return number("SELECT (SELECT count(*) FROM version_choice WHERE source=" + row +
                      ")+(SELECT count(*) FROM copy_choice WHERE source=" + row +
                      ")+(SELECT count(*) FROM store_migration WHERE source=" + row +
                      ")+(SELECT count(*) FROM source_prefs WHERE source=" + row +
                      " AND ok_unix IS NOT NULL)");
    }
    static std::vector<std::int64_t> order(const ptv::Library &library)
    {
        std::vector<std::int64_t> ids;
        for (const auto &source : library.sources())
            ids.push_back(source.id);
        return ids;
    }
    static ptv::SourcePrefs prefs(const ptv::Library &library, std::int64_t id)
    {
        for (const auto &row : library.source_prefs())
            if (row.source == id)
                return row;
        return {};
    }
    std::string directory, path;
};

TEST_F(LibraryV2, MigratesOnceAndIsIdempotent)
{
    write_release_140();
    const auto before = number("SELECT count(*) FROM sqlite_master");
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
        EXPECT_EQ(order(library), (std::vector<std::int64_t>{1, 2, 3, 4, 5}));
        const auto rows = library.source_prefs();
        ASSERT_EQ(rows.size(), 5u);
        for (std::size_t i = 0; i < rows.size(); ++i)
        {
            EXPECT_EQ(rows[i].source, static_cast<std::int64_t>(i + 1));
            EXPECT_EQ(rows[i].position, static_cast<std::int64_t>(i));
            EXPECT_TRUE(rows[i].enabled);
            EXPECT_EQ(rows[i].outcome, ptv::SourceOutcome::none);
        }
    }
    EXPECT_EQ(number("PRAGMA user_version"), 2);
    // Four tables (three with their key's index) and two triggers; nothing else changes.
    EXPECT_EQ(number("SELECT count(*) FROM sqlite_master"), before + 9);
    for (const char *table : {"source_prefs", "version_choice", "copy_choice", "store_migration"})
        EXPECT_EQ(number(std::string("SELECT count(*) FROM sqlite_master WHERE type='table' AND "
                                     "name='") +
                         table + "'"),
                  1)
            << table;
    EXPECT_EQ(number("SELECT count(*) FROM pragma_table_info('sources')"), 8);
    // Reopening writes nothing: not a byte of the file changes.
    const auto bytes = [&]
    {
        std::ifstream file(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), {});
    };
    const auto before_reopen = bytes();
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
    }
    EXPECT_TRUE(bytes() == before_reopen);
    // Run again from a lowered version, as a restored v1 copy would: the same rows.
    ASSERT_TRUE(exec("UPDATE source_prefs SET enabled=0 WHERE source=5; PRAGMA user_version=1"));
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
        EXPECT_FALSE(prefs(library, 5).enabled);
        EXPECT_EQ(library.source_prefs().size(), 5u);
    }
    EXPECT_EQ(number("PRAGMA user_version"), 2);
    EXPECT_EQ(number("SELECT count(*) FROM sqlite_master WHERE type='trigger' AND name LIKE "
                     "'v2_%'"),
              2);
}

TEST_F(LibraryV2, AnOlderBuildOpensIt)
{
    write_release_140();
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
        ASSERT_TRUE(library.set_source_order({1, 5, 2, 3, 4}));
        ASSERT_TRUE(library.set_source_enabled(4, false));
        EXPECT_EQ(order(library), (std::vector<std::int64_t>{1, 5, 2, 3, 4}));
    }
    choose(3);
    // 01.000.140 opens it: its schema script and migrate_v1 run without an error.
    const auto schema = number("PRAGMA schema_version");
    {
        release140::Library old(path);
        ASSERT_TRUE(old.ok());
        EXPECT_EQ(old.ids(), "1,2,3,4,5");
    }
    EXPECT_EQ(number("PRAGMA schema_version"), schema);
    EXPECT_EQ(number("PRAGMA user_version"), 2);
    EXPECT_EQ(number("PRAGMA foreign_key_check"), -1); // no row: every key holds
    EXPECT_EQ(choices(3), 4);
    // And this build again: order, off and the choices are as they were.
    ptv::Library library;
    ASSERT_TRUE(library.open(path));
    EXPECT_EQ(order(library), (std::vector<std::int64_t>{1, 5, 2, 3, 4}));
    EXPECT_FALSE(prefs(library, 4).enabled);
    EXPECT_EQ(choices(3), 4);
}

TEST_F(LibraryV2, OlderBuildsPositionalInsertsStillWork)
{
    write_release_140();
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
    }
    release140::Library old(path);
    ASSERT_TRUE(old.ok());
    // Every positional INSERT that release writes: sources, its HTTP rows, hosts, resume items.
    ASSERT_TRUE(old.save(6, 1, "Playlist #6", "https://lists.example.invalid/six.m3u", {}, {}, {},
                         iptv::CustomSourceId("https://lists.example.invalid/six.m3u")));
    ASSERT_TRUE(old.move_primary(3, kBackup, kPanel));
    ASSERT_TRUE(old.exec("INSERT INTO resume_items VALUES('vod:1:0:6',6,'1',100,'Title',"
                         "'https://media.example.invalid/6.mp4','','Films',0,'','','','','','','',"
                         "'','','','')"));
    EXPECT_EQ(old.ids(), "1,2,3,4,5,6");
    EXPECT_EQ(number("SELECT count(*) FROM source_hosts WHERE source=3"), 2);
}

TEST_F(LibraryV2, EditingASourceInAnOlderBuildDropsItsChoices)
{
    write_release_140();
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
        ASSERT_TRUE(library.set_source_order({1, 3, 2, 4, 5}));
        ASSERT_TRUE(library.set_source_enabled(3, false));
    }
    choose(3);
    choose(5);
    release140::Library old(path);
    ASSERT_TRUE(old.ok());
    // A new password: that account's choices and its last refresh go; its place and off stay.
    ASSERT_TRUE(old.save(3, 2, "Xtream Codes account", kPanel, "viewer", "changed"));
    EXPECT_EQ(choices(3), 0);
    EXPECT_EQ(number("SELECT outcome FROM source_prefs WHERE source=3"), 0);
    EXPECT_EQ(number("SELECT position FROM source_prefs WHERE source=3"), 1);
    EXPECT_EQ(number("SELECT enabled FROM source_prefs WHERE source=3"), 0);
    EXPECT_EQ(choices(5), 4);
    // A rename or a new schedule is no new account.
    ASSERT_TRUE(old.save(5, 1, "Renamed", "https://lists.example.invalid/five.m3u"));
    EXPECT_EQ(choices(5), 4);
    // The slot reset that release does on Remove clears them as well, and turns the slot on.
    choose(3);
    ASSERT_TRUE(old.save(3, 2, "Xtream Codes account", ""));
    EXPECT_EQ(choices(3), 0);
    EXPECT_EQ(number("SELECT enabled FROM source_prefs WHERE source=3"), 1);
    EXPECT_EQ(number("SELECT position FROM source_prefs WHERE source=3"), 1);
    // Removing a row takes everything of it.
    ASSERT_TRUE(old.remove(5));
    EXPECT_EQ(choices(5), 0);
    EXPECT_EQ(number("SELECT count(*) FROM source_prefs WHERE source=5"), 0);
}

// M9: an Xtream address move rewrites sources.url and keeps the account's data.
TEST_F(LibraryV2, ReorderingXtreamAddressesKeepsChoices)
{
    write_release_140();
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
    }
    choose(3);
    {
        release140::Library old(path);
        ASSERT_TRUE(old.ok());
        ASSERT_TRUE(old.move_primary(3, kBackup, kPanel));
    }
    EXPECT_EQ(
        number("SELECT count(*) FROM sources WHERE id=3 AND url='" + std::string(kBackup) + "'"),
        1);
    EXPECT_EQ(choices(3), 4);
    // The same through this build's address list.
    ptv::Library library;
    ASSERT_TRUE(library.open(path));
    std::vector<ptv::SourceHost> hosts(2);
    hosts[0].url = kPanel;
    hosts[1].url = kBackup;
    ASSERT_TRUE(library.save_hosts(3, hosts));
    EXPECT_EQ(
        number("SELECT count(*) FROM sources WHERE id=3 AND url='" + std::string(kPanel) + "'"), 1);
    EXPECT_EQ(choices(3), 4);
}

TEST_F(LibraryV2, ChangingAPlaylistUrlDropsItsChoices)
{
    write_release_140();
    ptv::Library library;
    ASSERT_TRUE(library.open(path));
    choose(5);
    const auto sources = library.sources();
    auto source =
        *std::find_if(sources.begin(), sources.end(), [](const auto &row) { return row.id == 5; });
    source.url = "https://lists.example.invalid/other.m3u";
    ASSERT_TRUE(library.save_source(&source));
    EXPECT_EQ(choices(5), 0);
    EXPECT_EQ(prefs(library, 5).outcome, ptv::SourceOutcome::none);
    EXPECT_EQ(prefs(library, 5).position, 4);
}

TEST_F(LibraryV2, ASourceAddedByAnOlderBuildIsOnAndLast)
{
    write_release_140();
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
        ASSERT_TRUE(library.set_source_order({5, 1, 2, 3, 4}));
    }
    {
        release140::Library old(path);
        ASSERT_TRUE(old.ok());
        ASSERT_TRUE(old.save(7, 1, "Playlist #7", "https://lists.example.invalid/seven.m3u", {}, {},
                             {}, iptv::CustomSourceId("https://lists.example.invalid/seven.m3u")));
        ASSERT_TRUE(old.save(6, 1, "Playlist #6", "https://lists.example.invalid/six.m3u", {}, {},
                             {}, iptv::CustomSourceId("https://lists.example.invalid/six.m3u")));
    }
    ptv::Library library;
    ASSERT_TRUE(library.open(path));
    EXPECT_EQ(order(library), (std::vector<std::int64_t>{5, 1, 2, 3, 4, 6, 7}));
    EXPECT_EQ(number("SELECT count(*) FROM source_prefs WHERE source IN (6,7) AND enabled=1"), 2);
    EXPECT_EQ(prefs(library, 6).position, 5);
    EXPECT_EQ(prefs(library, 7).position, 6);
    EXPECT_TRUE(library.set_source_enabled(7, false));
    // So is one this build adds.
    ptv::SavedSource added{0, 1, "Added", "https://lists.example.invalid/added.m3u", {}, {}, {}};
    ASSERT_TRUE(library.save_source(&added));
    EXPECT_EQ(order(library).back(), added.id);
}

TEST_F(LibraryV2, OutcomesAndOrderArePerRow)
{
    write_release_140();
    ptv::Library library;
    ASSERT_TRUE(library.open(path));
    ASSERT_TRUE(library.save_source_outcome(2, ptv::SourceOutcome::ok, 1000));
    ASSERT_TRUE(library.save_source_outcome(5, ptv::SourceOutcome::ok, 1100));
    ASSERT_TRUE(library.save_source_outcome(5, ptv::SourceOutcome::sign_in, 1200));
    EXPECT_EQ(prefs(library, 2).ok_unix, 1000);
    EXPECT_EQ(prefs(library, 5).outcome, ptv::SourceOutcome::sign_in);
    EXPECT_EQ(prefs(library, 5).outcome_unix, 1200);
    EXPECT_EQ(prefs(library, 5).ok_unix, 1100);
    EXPECT_FALSE(library.save_source_outcome(99, ptv::SourceOutcome::ok, 1000));
    EXPECT_FALSE(library.set_source_enabled(99, false));
    // A partial order puts the rest after it, in their order.
    ASSERT_TRUE(library.set_source_order({4, 2}));
    EXPECT_EQ(order(library), (std::vector<std::int64_t>{4, 2, 1, 3, 5}));
}

// A connection without foreign keys still leaves no row of a removed source.
TEST_F(LibraryV2, RemovingASourceLeavesNoRowEvenWithoutForeignKeys)
{
    write_release_140();
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
    }
    choose(5);
    ASSERT_TRUE(exec("PRAGMA foreign_keys=OFF; DELETE FROM sources WHERE id=5"));
    EXPECT_EQ(choices(5), 0);
    EXPECT_EQ(number("SELECT count(*) FROM source_prefs WHERE source=5"), 0);
}

// The migration fails as on a full drive: the library still opens, as an older build left it.
TEST_F(LibraryV2, AFailedMigrationStillOpensTheLibrary)
{
    write_release_140();
    ASSERT_TRUE(exec("CREATE VIEW source_prefs AS SELECT 1 AS source"));
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
        EXPECT_EQ(order(library), (std::vector<std::int64_t>{1, 2, 3, 4, 5}));
        EXPECT_TRUE(library.source_prefs().empty());
        ptv::SavedSource added{0,  1,  "Added", "https://lists.example.invalid/added.m3u",
                               {}, {}, {}};
        EXPECT_TRUE(library.save_source(&added));
        EXPECT_EQ(library.sources().size(), 6u);
    }
    EXPECT_EQ(number("PRAGMA user_version"), 1);
    EXPECT_EQ(number("SELECT count(*) FROM sqlite_master WHERE name='version_choice'"), 0);
    // The next open tries again.
    ASSERT_TRUE(exec("DROP VIEW source_prefs"));
    ptv::Library library;
    ASSERT_TRUE(library.open(path));
    EXPECT_EQ(number("PRAGMA user_version"), 2);
    EXPECT_EQ(library.source_prefs().size(), 6u);
}

// Each slot kind's reset in that release: off before, on after; an edit keeps it off.
TEST_F(LibraryV2, AnOlderBuildsSlotResetTurnsTheSlotOn)
{
    write_release_140();
    {
        release140::Library old(path);
        ASSERT_TRUE(old.save(4, 3, "MAC-code portal", "http://portal.example.invalid/c/", {}, {},
                             "00:1A:79:00:00:01"));
    }
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
        for (const std::int64_t id : {2, 3, 4, 5})
            ASSERT_TRUE(library.set_source_enabled(id, false));
    }
    release140::Library old(path);
    ASSERT_TRUE(old.save(2, 1, "Custom playlist", "https://lists.example.invalid/two.m3u"));
    EXPECT_EQ(number("SELECT enabled FROM source_prefs WHERE source=2"), 0);
    ASSERT_TRUE(old.save(2, 1, "Custom playlist", ""));
    ASSERT_TRUE(old.save(3, 2, "Xtream Codes account", ""));
    ASSERT_TRUE(old.save(4, 3, "MAC-code portal", ""));
    EXPECT_EQ(number("SELECT count(*) FROM source_prefs WHERE source IN (2,3,4) AND enabled=1"), 3);
    EXPECT_EQ(number("SELECT enabled FROM source_prefs WHERE source=5"), 0);
}

// Copy groups are (copy key, country); the key is a uint64 hash stored as int64.
TEST_F(LibraryV2, CopyChoicesAreByKeyAndCountry)
{
    write_release_140();
    constexpr std::uint64_t key = 0xF00DCAFE12345678ull; // above INT64_MAX
    static_assert(key > static_cast<std::uint64_t>(INT64_MAX));
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
        EXPECT_FALSE(library.copy_choice(key, "GB"));
        ASSERT_TRUE(library.save_copy_choice(key, "GB", {3, "live:3:uk", 100}));
        ASSERT_TRUE(library.save_copy_choice(key, "US", {5, "live:5:us", 110}));
        ASSERT_TRUE(library.save_copy_choice(key, "", {2, "live:2:any", 120}));
        ASSERT_TRUE(library.save_copy_choice(1, "GB", {2, "live:2:one", 130}));
        ASSERT_TRUE(library.save_copy_choice(key, "GB", {3, "live:3:uk2", 140}));
        EXPECT_FALSE(library.save_copy_choice(key, "G B", {3, "live:3:uk", 100}));
        EXPECT_FALSE(library.save_copy_choice(key, "GB", {0, "live:3:uk", 100}));
        // Key 0 is a lone row: never saved, never found.
        EXPECT_FALSE(library.save_copy_choice(0, "GB", {3, "live:3:uk", 100}));
        EXPECT_FALSE(library.copy_choice(0, "GB"));
    }
    EXPECT_EQ(number("SELECT count(*) FROM copy_choice"), 4);
    EXPECT_EQ(number("SELECT copy_key FROM copy_choice WHERE country='US'"),
              static_cast<std::int64_t>(key));
    EXPECT_LT(number("SELECT copy_key FROM copy_choice WHERE country='US'"), 0);
    ASSERT_TRUE(exec("INSERT INTO copy_choice VALUES(0,'GB',3,'live:3:lone',1)"));
    ptv::Library library;
    ASSERT_TRUE(library.open(path));
    EXPECT_FALSE(library.copy_choice(0, "GB")); // even when a row has it
    const auto uk = library.copy_choice(key, "GB");
    ASSERT_TRUE(uk);
    EXPECT_EQ(uk->source, 3);
    EXPECT_EQ(uk->item, "live:3:uk2");
    EXPECT_EQ(uk->chosen, 140);
    ASSERT_TRUE(library.copy_choice(key, "US"));
    EXPECT_EQ(library.copy_choice(key, "US")->item, "live:5:us");
    // One group whatever the case.
    ASSERT_TRUE(library.copy_choice(key, "gb"));
    EXPECT_EQ(library.copy_choice(key, "gb")->item, "live:3:uk2");
    ASSERT_TRUE(library.save_copy_choice(key, "us", {5, "live:5:us2", 150}));
    EXPECT_EQ(library.copy_choice(key, "US")->item, "live:5:us2");
    ASSERT_TRUE(library.copy_choice(key, ""));
    EXPECT_EQ(library.copy_choice(key, "")->source, 2);
    EXPECT_FALSE(library.copy_choice(key, "FR"));
    EXPECT_FALSE(library.copy_choice(key ^ 1, "GB"));
    // A new account on row 3 drops its choice; the others stay.
    release140::Library old(path);
    ASSERT_TRUE(old.save(3, 2, "Xtream Codes account", kPanel, "viewer", "changed"));
    EXPECT_FALSE(library.copy_choice(key, "GB"));
    EXPECT_TRUE(library.copy_choice(key, "US"));
}

// A counter is the store's with that fingerprint: a restored backup from another console never
// applies its tries.
TEST_F(LibraryV2, StoreMigrationTriesFollowTheStoresFingerprint)
{
    write_release_140();
    constexpr std::uint64_t here = 0x8000000000000001ull, there = 0x7000000000000002ull;
    ptv::Library library;
    ASSERT_TRUE(library.open(path));
    EXPECT_EQ(library.store_migration_tries(3, here, "movies"), 0);
    ASSERT_TRUE(library.count_store_migration_try(3, here, "movies", 100));
    ASSERT_TRUE(library.count_store_migration_try(3, here, "movies", 200));
    ASSERT_TRUE(library.count_store_migration_try(3, here, "series", 200));
    ASSERT_TRUE(library.count_store_migration_try(3, there, "movies", 300));
    EXPECT_FALSE(library.count_store_migration_try(3, 0, "movies", 300));
    EXPECT_EQ(library.store_migration_tries(3, here, "movies"), 2);
    EXPECT_EQ(library.store_migration_tries(3, here, "series"), 1);
    EXPECT_EQ(library.store_migration_tries(3, there, "movies"), 1);
    EXPECT_EQ(library.store_migration_tries(5, here, "movies"), 0);
    EXPECT_EQ(number("SELECT last_try FROM store_migration WHERE source=3 AND list='movies' AND "
                     "source_fp=" +
                     std::to_string(static_cast<std::int64_t>(here))),
              200);
}

// A table gone with its trigger left fails every write to sources, in that release too; the next
// open makes it again.
TEST_F(LibraryV2, AMissingTableIsMadeAgain)
{
    write_release_140();
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
        ASSERT_TRUE(library.set_source_enabled(5, false));
    }
    choose(3);
    ASSERT_TRUE(exec("DROP TABLE version_choice"));
    {
        release140::Library old(path);
        ASSERT_TRUE(old.ok());
        EXPECT_FALSE(old.save(5, 1, "Renamed", "https://lists.example.invalid/five.m3u"));
    }
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
        EXPECT_FALSE(prefs(library, 5).enabled);
    }
    EXPECT_EQ(number("SELECT count(*) FROM sqlite_master WHERE type='table' AND "
                     "name='version_choice'"),
              1);
    EXPECT_EQ(number("PRAGMA user_version"), 2);
    EXPECT_EQ(number("SELECT count(*) FROM source_prefs"), 5);
    release140::Library old(path);
    ASSERT_TRUE(old.ok());
    ASSERT_TRUE(old.save(5, 1, "Renamed", "https://lists.example.invalid/five.m3u"));
    ASSERT_TRUE(old.save(3, 2, "Xtream Codes account", kPanel, "viewer", "changed"));
    EXPECT_EQ(choices(3), 0);
    ASSERT_TRUE(old.move_primary(3, kBackup, kPanel));
    ASSERT_TRUE(old.save(6, 1, "Playlist #6", "https://lists.example.invalid/six.m3u", {}, {}, {},
                         iptv::CustomSourceId("https://lists.example.invalid/six.m3u")));
    ASSERT_TRUE(old.remove(6));
    EXPECT_EQ(old.ids(), "1,2,3,4,5");
    // A missing trigger is made again.
    ASSERT_TRUE(exec("DROP TRIGGER v2_source_removed"));
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
    }
    EXPECT_EQ(number("SELECT count(*) FROM sqlite_master WHERE type='trigger' AND "
                     "name='v2_source_removed'"),
              1);
}

// A later version owns the schema: nothing is made again, and it is never lowered.
TEST_F(LibraryV2, ALaterVersionIsLeftAlone)
{
    write_release_140();
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
    }
    ASSERT_TRUE(exec("DROP TRIGGER v2_source_removed; PRAGMA user_version=3"));
    const auto schema = number("PRAGMA schema_version");
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
        EXPECT_EQ(library.sources().size(), 5u);
    }
    EXPECT_EQ(number("PRAGMA user_version"), 3);
    EXPECT_EQ(number("PRAGMA schema_version"), schema);
    EXPECT_EQ(number("SELECT count(*) FROM sqlite_master WHERE type='trigger' AND "
                     "name='v2_source_removed'"),
              0);
}

// A trigger by the right name with an older rule is made again; a whole library is not touched.
TEST_F(LibraryV2, ATriggerWithAnOlderRuleIsMadeAgain)
{
    write_release_140();
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
    }
    const auto whole = number("PRAGMA schema_version");
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
    }
    EXPECT_EQ(number("PRAGMA schema_version"), whole);
    // The rule before a reset turned the slot on.
    ASSERT_TRUE(exec("DROP TRIGGER v2_source_changed; CREATE TRIGGER v2_source_changed AFTER "
                     "UPDATE ON sources WHEN OLD.url<>NEW.url BEGIN DELETE FROM version_choice "
                     "WHERE source=OLD.id; END"));
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
        ASSERT_TRUE(library.set_source_enabled(5, false));
    }
    release140::Library old(path);
    ASSERT_TRUE(old.ok());
    ASSERT_TRUE(old.save(5, 1, "Playlist #5", ""));
    EXPECT_EQ(number("SELECT enabled FROM source_prefs WHERE source=5"), 1);
}

// copy_choice and store_migration of another shape are rebuilt; they hold only choices.
TEST_F(LibraryV2, ChoiceTablesOfAnotherShapeAreRebuilt)
{
    write_release_140();
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
    }
    // One at a time: each shape is checked on its own.
    ASSERT_TRUE(exec("DROP TABLE copy_choice; CREATE TABLE copy_choice (copy_key INTEGER PRIMARY "
                     "KEY,source INTEGER,item TEXT,chosen INTEGER)"));
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
    }
    EXPECT_EQ(number("SELECT count(*) FROM pragma_table_info('copy_choice') WHERE "
                     "name='country'"),
              1);
    ASSERT_TRUE(exec("DROP TABLE store_migration; CREATE TABLE store_migration (source INTEGER,"
                     "list TEXT,tries INTEGER,PRIMARY KEY(source,list))"));
    ptv::Library library;
    ASSERT_TRUE(library.open(path));
    EXPECT_EQ(number("SELECT count(*) FROM pragma_table_info('store_migration') WHERE "
                     "name='source_fp'"),
              1);
    ASSERT_TRUE(library.save_copy_choice(7, "GB", {3, "live:3", 1}));
    EXPECT_TRUE(library.copy_choice(7, "GB").has_value());
    EXPECT_TRUE(library.count_store_migration_try(3, 9, "movies", 100));
}

// When the table cannot be made, its triggers go so sources can still be edited.
TEST_F(LibraryV2, AMissingTableThatCannotBeMadeTakesItsTriggers)
{
    write_release_140();
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
    }
    ASSERT_TRUE(exec("DROP TABLE copy_choice; CREATE VIEW copy_choice AS SELECT 1 AS source"));
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
        EXPECT_EQ(library.sources().size(), 5u);
        ptv::SavedSource added{0,  1,  "Added", "https://lists.example.invalid/added.m3u",
                               {}, {}, {}};
        EXPECT_TRUE(library.save_source(&added));
    }
    EXPECT_EQ(number("SELECT count(*) FROM sqlite_master WHERE type='trigger' AND name LIKE "
                     "'v2_%'"),
              0);
    {
        release140::Library old(path);
        ASSERT_TRUE(old.ok());
        ASSERT_TRUE(old.save(5, 1, "Renamed", "https://lists.example.invalid/other.m3u"));
        ASSERT_TRUE(old.remove(6));
    }
    ASSERT_TRUE(exec("DROP VIEW copy_choice"));
    ptv::Library library;
    ASSERT_TRUE(library.open(path));
    EXPECT_EQ(number("SELECT count(*) FROM sqlite_master WHERE type='trigger' AND name LIKE "
                     "'v2_%'"),
              2);
    EXPECT_EQ(number("SELECT count(*) FROM sqlite_master WHERE type='table' AND "
                     "name='copy_choice'"),
              1);
}

// The process dies inside the migration's transaction.
int g_crash_at = 0;
const char *g_crash_needle = "CREATE TABLE IF NOT EXISTS copy_choice";
int trace_statement(unsigned, void *, void *, void *sql)
{
    const auto *text = static_cast<const char *>(sql);
    if (text != nullptr && std::strstr(text, g_crash_needle) != nullptr && --g_crash_at == 0)
        _exit(9);
    return 0;
}
int crash_on_open(sqlite3 *db, const char **, const void *)
{
    sqlite3_trace_v2(db, SQLITE_TRACE_STMT, trace_statement, nullptr);
    return SQLITE_OK;
}

TEST_F(LibraryV2, ACrashMidMigrationLeavesAUsableLibrary)
{
    write_release_140();
    const pid_t child = fork();
    ASSERT_GE(child, 0);
    if (child == 0)
    {
        g_crash_at = 1;
        sqlite3_auto_extension(reinterpret_cast<void (*)()>(crash_on_open));
        ptv::Library library;
        (void)library.open(path);
        _exit(0);
    }
    int status = 0;
    ASSERT_EQ(waitpid(child, &status, 0), child);
    ASSERT_TRUE(WIFEXITED(status));
    ASSERT_EQ(WEXITSTATUS(status), 9); // it died there, with source_prefs already created
    EXPECT_TRUE(std::filesystem::exists(path + "-journal"));
    // The older build finds the library as it left it.
    {
        release140::Library old(path);
        ASSERT_TRUE(old.ok());
        EXPECT_EQ(old.ids(), "1,2,3,4,5");
    }
    EXPECT_EQ(number("PRAGMA user_version"), 1);
    EXPECT_EQ(number("SELECT count(*) FROM sqlite_master WHERE name='source_prefs'"), 0);
    EXPECT_EQ(text("PRAGMA integrity_check"), "ok");
    // This build migrates on its next open.
    ptv::Library library;
    ASSERT_TRUE(library.open(path));
    EXPECT_EQ(number("PRAGMA user_version"), 2);
    EXPECT_EQ(library.source_prefs().size(), 5u);
    EXPECT_EQ(library.sources().size(), 5u);
}

// The process dies inside a repair, with the old trigger dropped: the journal brings it back.
TEST_F(LibraryV2, ACrashMidRepairLeavesAUsableLibrary)
{
    write_release_140();
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
        ASSERT_TRUE(library.set_source_enabled(5, false));
    }
    ASSERT_TRUE(exec("DROP TRIGGER v2_source_changed; CREATE TRIGGER v2_source_changed AFTER "
                     "UPDATE ON sources WHEN OLD.url<>NEW.url BEGIN DELETE FROM version_choice "
                     "WHERE source=OLD.id; END"));
    const pid_t child = fork();
    ASSERT_GE(child, 0);
    if (child == 0)
    {
        g_crash_needle = "CREATE TRIGGER v2_source_changed";
        g_crash_at = 1;
        sqlite3_auto_extension(reinterpret_cast<void (*)()>(crash_on_open));
        ptv::Library library;
        (void)library.open(path);
        _exit(0);
    }
    int status = 0;
    ASSERT_EQ(waitpid(child, &status, 0), child);
    ASSERT_TRUE(WIFEXITED(status));
    ASSERT_EQ(WEXITSTATUS(status), 9); // after DROP TRIGGER, before its CREATE
    EXPECT_TRUE(std::filesystem::exists(path + "-journal"));
    {
        release140::Library old(path);
        ASSERT_TRUE(old.ok());
        ASSERT_TRUE(old.save(2, 1, "Custom playlist", "https://lists.example.invalid/two.m3u"));
        EXPECT_EQ(old.ids(), "1,2,3,4,5");
    }
    EXPECT_EQ(text("PRAGMA integrity_check"), "ok");
    EXPECT_EQ(number("SELECT count(*) FROM sqlite_master WHERE type='trigger' AND name LIKE "
                     "'v2_%'"),
              2);
    EXPECT_EQ(number("SELECT enabled FROM source_prefs WHERE source=5"), 0);
    // The next open repairs it: a reset slot is turned on by the current rule.
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
    }
    release140::Library old(path);
    ASSERT_TRUE(old.ok());
    ASSERT_TRUE(old.save(5, 1, "Playlist #5", ""));
    EXPECT_EQ(number("SELECT enabled FROM source_prefs WHERE source=5"), 1);
}

// Upgrade, use, downgrade and use, upgrade again.
TEST_F(LibraryV2, DowngradeRoundTrip)
{
    write_release_140();
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
        ASSERT_TRUE(library.set_source_order({1, 5, 3, 2, 4}));
        ASSERT_TRUE(library.set_source_enabled(2, false));
        ASSERT_TRUE(library.save_source_outcome(5, ptv::SourceOutcome::ok, 1000));
    }
    choose(3);
    choose(2);
    {
        release140::Library old(path);
        ASSERT_TRUE(old.ok());
        EXPECT_EQ(old.ids(), "1,2,3,4,5");
        ASSERT_TRUE(old.move_primary(3, kBackup, kPanel)); // keeps 3's choices
        ASSERT_TRUE(old.save(2, 1, "Custom playlist", "https://lists.example.invalid/new.m3u"));
        ASSERT_TRUE(old.remove(5));
        ASSERT_TRUE(old.save(6, 1, "Playlist #6", "https://lists.example.invalid/six.m3u", {}, {},
                             {}, iptv::CustomSourceId("https://lists.example.invalid/six.m3u")));
        EXPECT_EQ(old.ids(), "1,2,3,4,6");
    }
    {
        release140::Library again(path);
        ASSERT_TRUE(again.ok());
    }
    ptv::Library library;
    ASSERT_TRUE(library.open(path));
    EXPECT_EQ(order(library), (std::vector<std::int64_t>{1, 3, 2, 4, 6}));
    EXPECT_FALSE(prefs(library, 2).enabled);
    EXPECT_EQ(choices(2), 0);
    EXPECT_EQ(choices(3), 4);
    EXPECT_EQ(number("SELECT count(*) FROM source_prefs WHERE source=5"), 0);
    EXPECT_TRUE(prefs(library, 6).enabled);
    EXPECT_EQ(text("PRAGMA integrity_check"), "ok");
    EXPECT_EQ(number("PRAGMA user_version"), 2);
}
} // namespace
