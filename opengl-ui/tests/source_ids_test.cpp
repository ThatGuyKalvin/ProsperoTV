// ProsperoTV - Source IDs survive deletion, migration and failed writes.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/library.hpp"
#include "tv/model.hpp"
#include "tv/source_identity.hpp"
#include "legacy_library.hpp"
#include "host_platform.hpp"
#include "iptv_store.h"
#include "list_shown.hpp"

#include <gtest/gtest.h>
#include <sqlite3.h>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <memory>
#include <algorithm>
#include <array>
#include <fstream>
#include <string>

namespace
{
class SourceIdTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        char path[] = "/tmp/prosperotv-source-ids-XXXXXX";
        const char *created = mkdtemp(path);
        ASSERT_NE(created, nullptr);
        directory = created;
        db_path = directory + "/library.sqlite3";
    }

    void TearDown() override
    {
        if (!directory.empty())
            std::filesystem::remove_all(directory);
    }

    bool run_sql(const char *sql)
    {
        sqlite3 *db = nullptr;
        const int opened = sqlite3_open(db_path.c_str(), &db);
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> connection(db, sqlite3_close);
        return opened == SQLITE_OK && sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
    }

    std::int64_t number(const std::string &sql) const
    {
        return legacy::number(db_path, sql);
    }

    static const ptv::SavedSource &row(const std::vector<ptv::SavedSource> &sources,
                                       std::int64_t id)
    {
        const auto found = std::find_if(sources.begin(), sources.end(),
                                        [id](const auto &source) { return source.id == id; });
        EXPECT_NE(found, sources.end()) << id;
        static const ptv::SavedSource none;
        return found == sources.end() ? none : *found;
    }

    // Rows of one table that belong to a source row.
    std::int64_t rows_of(const char *table, std::int64_t id) const
    {
        return number(std::string("SELECT count(*) FROM ") + table +
                      " WHERE source=" + std::to_string(id));
    }

    std::string directory, db_path;
};

TEST_F(SourceIdTest, NumbersShareOneSequenceAcrossSourceKinds)
{
    ptv::Library library;
    ASSERT_TRUE(library.open(db_path));

    ptv::SavedSource sources[] = {
        {0, 1, {}, "https://example.invalid/list.m3u", {}, {}, {}},
        {0, 2, {}, "https://example.invalid", "viewer", "test", {}},
        {0, 3, {}, "https://example.invalid/portal.php", {}, {}, "00:1A:79:12:34:56"},
        {0, 4, {}, "http://192.0.2.4", {}, {}, {}},
        {0, 5, {}, "http://192.0.2.5:9981", {}, {}, {}},
        {0, 1, "usb-list.m3u8", "/mnt/usb0/usb-list.m3u8", {}, {}, {}},
        {0, 1, "Named playlist", "https://example.invalid/named.m3u", {}, {}, {}}};
    const char *names[] = {"Playlist #5",   "Xtream account #6", "MAC-code portal #7",
                           "HDHomeRun #8",  "Tvheadend #9",      "usb-list.m3u8",
                           "Named playlist"};
    for (std::size_t i = 0; i < std::size(sources); ++i)
    {
        ASSERT_TRUE(library.save_source(&sources[i]));
        EXPECT_EQ(sources[i].id, static_cast<std::int64_t>(i) + 5);
        EXPECT_EQ(sources[i].name, names[i]);
        ASSERT_TRUE(library.remove_source(sources[i].id));
    }
}

TEST_F(SourceIdTest, OpensLegacyDatabaseAndRemembersDeletedIdsAfterReopening)
{
    ASSERT_TRUE(run_sql(
        "CREATE TABLE sources (id INTEGER PRIMARY KEY,kind INTEGER NOT NULL,name TEXT NOT NULL,"
        "url TEXT NOT NULL,username TEXT NOT NULL,password TEXT NOT NULL,mac TEXT NOT NULL,"
        "schedule INTEGER NOT NULL CHECK(schedule BETWEEN 0 AND 2));"
        "INSERT INTO sources VALUES(2,1,'Custom playlist','','','','',0),"
        "(16,1,'Legacy list','https://example.invalid/old.m3u','','','',2),"
        "(17,1,'Deleted list','https://example.invalid/deleted.m3u','','','',2);"));

    ptv::Library library;
    ASSERT_TRUE(library.open(db_path));
    auto saved = library.sources();
    ASSERT_EQ(saved.size(), 3u);
    EXPECT_EQ(saved[0].id, 2);
    EXPECT_EQ(saved[1].id, 16);
    EXPECT_EQ(saved[1].name, "Legacy list");
    ASSERT_TRUE(library.remove_source(17));
    ASSERT_TRUE(library.close());

    ASSERT_TRUE(library.open(db_path));
    ptv::SavedSource playlist{0, 1, {}, "https://example.invalid/new.m3u", {}, {}, {}};
    ASSERT_TRUE(library.save_source(&playlist));
    EXPECT_EQ(playlist.id, 18);
    EXPECT_EQ(playlist.name, "Playlist #18");
    playlist.schedule = ptv::RefreshSchedule::weekly;
    ASSERT_TRUE(library.save_source(&playlist));
    EXPECT_EQ(playlist.id, 18);
    ASSERT_TRUE(library.remove_source(18));

    ptv::SavedSource next{0, 1, {}, "https://example.invalid/next.m3u", {}, {}, {}};
    ASSERT_TRUE(library.save_source(&next));
    EXPECT_EQ(next.id, 19);
    EXPECT_EQ(next.name, "Playlist #19");
}

TEST_F(SourceIdTest, AFailedSaveRollsBackTheSourceAndSequence)
{
    ptv::Library library;
    ASSERT_TRUE(library.open(db_path));
    ASSERT_TRUE(run_sql("CREATE TRIGGER refuse_headers BEFORE INSERT ON source_extra_headers "
                        "BEGIN SELECT RAISE(ABORT,'Refuse headers'); END;"));
    ptv::SavedSource source{0, 1, {}, "https://example.invalid/input.m3u", {}, {}, {}};
    EXPECT_FALSE(library.save_source(&source));
    EXPECT_EQ(source.id, 0);
    EXPECT_TRUE(source.name.empty());
    EXPECT_TRUE(library.sources().empty());

    ASSERT_TRUE(run_sql("DROP TRIGGER refuse_headers;"));
    ASSERT_TRUE(library.save_source(&source));
    EXPECT_EQ(source.id, 5);
    EXPECT_EQ(source.name, "Playlist #5");
}

TEST_F(SourceIdTest, ABlankNameOnAnExistingSourceFallsBackToTheDefault)
{
    ptv::Library library;
    ASSERT_TRUE(library.open(db_path));
    ptv::SavedSource source{0, 4, "Tuner", "http://192.0.2.4", {}, {}, {}};
    ASSERT_TRUE(library.save_source(&source));
    source.name.clear();
    ASSERT_TRUE(library.save_source(&source));
    EXPECT_EQ(source.name, "HDHomeRun #" + std::to_string(source.id));
    EXPECT_EQ(library.sources()[0].name, source.name);

    ptv::SavedSource slot{2, 1, {}, "https://example.invalid/slot.m3u", {}, {}, {}};
    ASSERT_TRUE(library.save_source(&slot));
    EXPECT_EQ(slot.name, "Custom playlist");
}
TEST_F(SourceIdTest, CanonicalAddressesDropDefaultPortsAndCompareHosts)
{
    EXPECT_EQ(ptv::canonical_address(2, "HTTP://Panel.Example.invalid:80/"),
              "http://panel.example.invalid");
    EXPECT_EQ(ptv::canonical_address(2, "https://panel.example.invalid:443/player_api.php"),
              "https://panel.example.invalid");
    EXPECT_EQ(ptv::canonical_address(2, "http://panel.example.invalid:8080"),
              "http://panel.example.invalid:8080");
    EXPECT_EQ(ptv::canonical_address(2, "https://panel.example.invalid:80"),
              "https://panel.example.invalid:80");
    EXPECT_EQ(ptv::canonical_address(1, "/mnt/usb0/list.m3u"), "/mnt/usb0/list.m3u");
    EXPECT_TRUE(
        ptv::same_address(2, "http://panel.example.invalid:80", "http://PANEL.example.invalid"));
    EXPECT_FALSE(
        ptv::same_address(2, "http://panel.example.invalid", "http://panel.example.invalid2"));
    EXPECT_FALSE(
        ptv::same_address(2, "http://panel.example.invalid", "http://panel.example.invalid:8080"));
}

TEST_F(SourceIdTest, LegacyLibraryKeepsEveryRecordAndIsSeededWithTodaysFingerprints)
{
    ASSERT_TRUE(legacy::write_library(db_path));
    const char *tables[] = {"resume_items",   "playback_progress", "guide_timing",
                            "source_guide",   "guide_mapping",     "account_info",
                            "category_rules", "hidden_categories"};
    std::vector<std::int64_t> before;
    for (const char *table : tables)
        before.push_back(number(std::string("SELECT count(*) FROM ") + table));
    EXPECT_EQ(number("PRAGMA user_version"), 0);
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(db_path));
        const auto saved = library.sources();
        ASSERT_EQ(saved.size(), 5u);
        EXPECT_EQ(row(saved, 2).fingerprint, legacy::playlist_id());
        EXPECT_EQ(row(saved, 3).fingerprint, legacy::xtream_id());
        EXPECT_EQ(row(saved, 4).fingerprint, legacy::portal_id());
        EXPECT_EQ(row(saved, 5).fingerprint, legacy::tuner_id());
        EXPECT_TRUE(row(saved, 1).hosts.empty());
        for (const std::int64_t id : {2, 3, 4, 5})
        {
            const auto &source = row(saved, id);
            ASSERT_EQ(source.hosts.size(), 1u) << id;
            EXPECT_EQ(source.hosts[0].url, source.url);
            EXPECT_TRUE(source.hosts[0].enabled);
        }
        EXPECT_EQ(row(saved, 3).account.checked_unix, 1800000000);
        EXPECT_EQ(library.unfinished_vod(3, legacy::xtream_id()).size(), 1u);
        EXPECT_EQ(library.category_rules(legacy::xtream_id()).size(), 2u);
    }
    for (std::size_t i = 0; i < std::size(tables); ++i)
        EXPECT_EQ(number(std::string("SELECT count(*) FROM ") + tables[i]), before[i]) << tables[i];
    EXPECT_EQ(number("PRAGMA user_version"), 2);
    // Series tracks and library v2 follow the same address rules as the five existing triggers.
    EXPECT_EQ(number("SELECT count(*) FROM sqlite_master WHERE type='trigger' AND sql LIKE "
                     "'%NEW.kind<>2 AND OLD.url<>NEW.url%'"),
              7);
    EXPECT_EQ(number("SELECT count(*) FROM sqlite_master WHERE type='trigger' AND "
                     "name='series_tracks_source_changed' AND tbl_name='sources'"),
              1);
    EXPECT_EQ(number("SELECT count(*) FROM series_tracks"), 0);
    // Reopening writes nothing and does not touch the schema again.
    const auto schema = number("PRAGMA schema_version");
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(db_path));
        EXPECT_EQ(row(library.sources(), 3).fingerprint, legacy::xtream_id());
    }
    EXPECT_EQ(number("PRAGMA schema_version"), schema);
    EXPECT_EQ(number("PRAGMA user_version"), 2);
}

// The migration also keeps history, favourites, names, folders and the selection.
TEST_F(SourceIdTest, MigrationKeepsPerChannelRecordsAndGivesEverySourceOneIdentity)
{
    ASSERT_TRUE(legacy::write_library(db_path));
    const auto key = std::to_string(legacy::xtream_id());
    const std::string seed =
        "INSERT INTO channel_history VALUES(3,'a',1700000000,4),(2,'b',1700000000,1);"
        "INSERT INTO channel_order VALUES('" + key + "',1,'a',0),('" + key + "',0,'b',1);"
        "INSERT INTO hidden_channels VALUES('" + key + "','c');"
        "INSERT INTO channel_names VALUES('" + key + "','a','Renamed');"
        "INSERT INTO folders VALUES('Mine');"
        "INSERT INTO folder_channels VALUES('Mine','a');"
        "INSERT INTO selection VALUES(1,3);"
        "INSERT INTO last_channel VALUES(1,3,'a');";
    ASSERT_TRUE(run_sql(seed.c_str()));
    const char *tables[] = {"sources",         "channel_history", "channel_order",
                            "hidden_channels", "channel_names",   "folders",
                            "folder_channels", "selection",       "last_channel",
                            "category_rules",  "resume_items",    "playback_progress"};
    std::vector<std::int64_t> before;
    for (const char *table : tables)
        before.push_back(number(std::string("SELECT count(*) FROM ") + table));
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(db_path));
    }
    for (std::size_t i = 0; i < std::size(tables); ++i)
        EXPECT_EQ(number(std::string("SELECT count(*) FROM ") + tables[i]), before[i]) << tables[i];
    EXPECT_EQ(number("SELECT source FROM selection"), 3);
    EXPECT_EQ(number("SELECT count(*) FROM sources WHERE id NOT IN "
                     "(SELECT source FROM source_identity)"),
              0);
    EXPECT_EQ(number("SELECT count(*) FROM source_identity"), number("SELECT count(*) FROM sources"));
    EXPECT_EQ(rows_of("source_hosts", 3), 1);
}

TEST_F(SourceIdTest, XtreamAddressEditKeepsItsDataAndACredentialChangeStillClearsIt)
{
    ASSERT_TRUE(legacy::write_library(db_path));
    ptv::Library library;
    ASSERT_TRUE(library.open(db_path));
    auto xtream = row(library.sources(), 3);
    xtream.url = "https://mirror.example.invalid";
    ASSERT_TRUE(library.save_source(&xtream));
    EXPECT_EQ(xtream.url, "https://mirror.example.invalid");
    ASSERT_EQ(xtream.hosts.size(), 1u);
    EXPECT_EQ(xtream.hosts[0].url, xtream.url);
    EXPECT_EQ(xtream.fingerprint, legacy::xtream_id());
    for (const char *table :
         {"account_info", "guide_timing", "source_guide", "guide_mapping", "resume_items"})
        EXPECT_EQ(rows_of(table, 3), 1) << table;
    EXPECT_EQ(library.unfinished_vod(3, legacy::xtream_id()).size(), 1u);
    EXPECT_EQ(row(library.sources(), 3).url, "https://mirror.example.invalid");
    EXPECT_EQ(row(library.sources(), 3).fingerprint, legacy::xtream_id());

    // Raw SQL, as an older build would write it, keeps them too.
    ASSERT_TRUE(run_sql("UPDATE sources SET url='https://raw.example.invalid' WHERE id=3"));
    for (const char *table :
         {"account_info", "guide_timing", "source_guide", "guide_mapping", "resume_items"})
        EXPECT_EQ(rows_of(table, 3), 1) << table;

    xtream = row(library.sources(), 3);
    xtream.password = "changed";
    ASSERT_TRUE(library.save_source(&xtream));
    const auto renewed = iptv::XtreamSourceId({"https://raw.example.invalid", "viewer", "changed"});
    EXPECT_EQ(xtream.fingerprint, renewed);
    for (const char *table :
         {"account_info", "guide_timing", "source_guide", "guide_mapping", "resume_items"})
        EXPECT_EQ(rows_of(table, 3), 0) << table;
    // The PIN lock travels with the account; the kids approval does not.
    EXPECT_EQ(library.category_rules(renewed), (std::map<std::string, int>{{"Locked", 1}}));
    EXPECT_EQ(library.category_rules(legacy::xtream_id()).size(), 2u);
    EXPECT_EQ(number("SELECT count(*) FROM playback_progress"), 4);
}

TEST_F(SourceIdTest, OtherKindsStillResetOnANewAddress)
{
    ASSERT_TRUE(legacy::write_library(db_path));
    ptv::Library library;
    ASSERT_TRUE(library.open(db_path));
    auto playlist = row(library.sources(), 2);
    playlist.url = "https://lists.example.invalid/two.m3u";
    ASSERT_TRUE(library.save_source(&playlist));
    EXPECT_EQ(playlist.fingerprint, iptv::CustomSourceId(playlist.url));
    for (const char *table : {"guide_timing", "source_guide", "guide_mapping", "resume_items"})
        EXPECT_EQ(rows_of(table, 2), 0) << table;

    // A slot reset then a new list gives that list its own identity.
    ptv::SavedSource reset{2, 1, "Custom playlist", {}, {}, {}, {}};
    ASSERT_TRUE(library.save_source(&reset));
    EXPECT_TRUE(reset.hosts.empty());
    reset.url = "https://lists.example.invalid/three.m3u";
    ASSERT_TRUE(library.save_source(&reset));
    EXPECT_EQ(reset.fingerprint, iptv::CustomSourceId(reset.url));
    ASSERT_EQ(reset.hosts.size(), 1u);
    EXPECT_EQ(reset.hosts[0].url, reset.url);

    auto portal = row(library.sources(), 4);
    portal.mac = "00:1A:79:12:34:57";
    ASSERT_TRUE(library.save_source(&portal));
    EXPECT_EQ(portal.fingerprint, ptv::portal_fingerprint(portal.url, portal.mac));
    EXPECT_NE(portal.fingerprint, legacy::portal_id());
    EXPECT_EQ(rows_of("guide_mapping", 4), 0);

    auto tuner = row(library.sources(), 5);
    tuner.url = "http://192.0.2.5";
    ASSERT_TRUE(library.save_source(&tuner));
    EXPECT_NE(tuner.fingerprint, legacy::tuner_id());
    EXPECT_EQ(rows_of("resume_items", 5), 0);
    ASSERT_EQ(tuner.hosts.size(), 1u);
    EXPECT_EQ(tuner.hosts[0].url, "http://192.0.2.5");

    ptv::SavedSource usb{0, 1, "list.m3u", "/mnt/usb0/list.m3u", {}, {}, {}};
    ASSERT_TRUE(library.save_source(&usb));
    EXPECT_EQ(usb.fingerprint, iptv::CustomSourceId(usb.url));
    ASSERT_EQ(usb.hosts.size(), 1u);
    EXPECT_EQ(usb.hosts[0].url, usb.url);
}

TEST_F(SourceIdTest, AnOlderBuildsEditsAreRepairedOnOpen)
{
    ptv::SavedSource panel{0, 2, "Panel", "https://one.example.invalid", "viewer", "secret", {}};
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(db_path));
        ASSERT_TRUE(library.save_source(&panel));
        std::vector<ptv::SourceHost> hosts(3);
        hosts[0].url = "https://one.example.invalid";
        hosts[1].url = "https://two.example.invalid";
        hosts[2].url = "https://three.example.invalid";
        hosts[2].enabled = false;
        ASSERT_TRUE(library.save_hosts(panel.id, hosts));
        ASSERT_TRUE(library.set_category_rule(panel.fingerprint, "Locked", 1));
        ASSERT_TRUE(library.set_category_rule(panel.fingerprint, "Kids", 2));
        ASSERT_TRUE(library.save_account_info(panel.id, {1900000000, 2, 1800000000}));
    }
    // The older build points the address at the backup that was turned off.
    ASSERT_TRUE(run_sql("UPDATE sources SET url='https://three.example.invalid' WHERE id=5"));
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(db_path));
        const auto stored = row(library.sources(), panel.id);
        EXPECT_EQ(stored.url, "https://three.example.invalid");
        ASSERT_EQ(stored.hosts.size(), 3u);
        EXPECT_EQ(stored.hosts[0].url, "https://three.example.invalid");
        EXPECT_TRUE(stored.hosts[0].enabled);
        EXPECT_EQ(stored.hosts[1].url, "https://one.example.invalid");
        EXPECT_EQ(stored.fingerprint, panel.fingerprint);
        EXPECT_EQ(stored.account.checked_unix, 1800000000);
        // A save renumbers and leaves the order alone.
        auto renamed = stored;
        renamed.name = "Renamed";
        ASSERT_TRUE(library.save_source(&renamed));
        EXPECT_EQ(renamed.hosts[0].url, "https://three.example.invalid");
        EXPECT_EQ(number("SELECT min(position) FROM source_hosts WHERE source=5"), 0);
    }
    // Then changes the password: the backups turn off and the PIN rule follows.
    ASSERT_TRUE(run_sql("UPDATE sources SET password='changed' WHERE id=5"));
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(db_path));
        const auto stored = row(library.sources(), panel.id);
        const auto renewed =
            iptv::XtreamSourceId({"https://three.example.invalid", "viewer", "changed"});
        EXPECT_EQ(stored.fingerprint, renewed);
        ASSERT_EQ(stored.hosts.size(), 3u);
        EXPECT_TRUE(stored.hosts[0].enabled);
        for (std::size_t i = 1; i < 3; ++i)
        {
            EXPECT_FALSE(stored.hosts[i].enabled) << i;
            EXPECT_EQ(stored.hosts[i].flags, ptv::kHostCredentialsChanged) << i;
        }
        EXPECT_EQ(library.category_rules(renewed), (std::map<std::string, int>{{"Locked", 1}}));
        EXPECT_EQ(stored.account.checked_unix, 0);
    }
    // Then adds a source and empties another.
    ASSERT_TRUE(run_sql("INSERT INTO sources VALUES(9,1,'Added',"
                        "'https://lists.example.invalid/added.m3u','','','',0);"
                        "UPDATE sources SET url='',username='',password='' WHERE id=5"));
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(db_path));
        const auto added = row(library.sources(), 9);
        EXPECT_EQ(added.fingerprint, iptv::CustomSourceId(added.url));
        ASSERT_EQ(added.hosts.size(), 1u);
        EXPECT_EQ(added.hosts[0].url, added.url);
    }
    EXPECT_EQ(rows_of("source_hosts", 5), 0);
}

TEST_F(SourceIdTest, TheSameAccountIsRefusedOnEverySaveButMayStillBeRenamed)
{
    ptv::Library library;
    ASSERT_TRUE(library.open(db_path));
    ptv::SavedSource a{0, 2, "A", "http://panel.example.invalid:8080", "viewer", "secret", {}};
    ASSERT_TRUE(library.save_source(&a));
    std::int64_t duplicate = -1;
    ptv::SavedSource again{0, 2, "B", "http://panel.example.invalid:8080", "viewer", "secret", {}};
    EXPECT_FALSE(library.save_source(&again, 0, &duplicate));
    EXPECT_EQ(duplicate, a.id);
    EXPECT_EQ(again.id, 0);
    ptv::SavedSource other{0, 2, "C", "http://panel.example.invalid:8080", "other", "secret", {}};
    ASSERT_TRUE(library.save_source(&other, 0, &duplicate));
    EXPECT_EQ(duplicate, 0);

    // Edited away from that address, the account is still recognised.
    a.url = "https://moved.example.invalid";
    ASSERT_TRUE(library.save_source(&a));
    EXPECT_FALSE(library.save_source(&again, 0, &duplicate));
    EXPECT_EQ(duplicate, a.id);
    // So is one a backup address names, or an import that carries its fingerprint.
    std::vector<ptv::SourceHost> hosts(2);
    hosts[0].url = a.url;
    hosts[1].url = "https://backup.example.invalid:443";
    ASSERT_TRUE(library.save_hosts(a.id, hosts));
    ptv::SavedSource backup{0, 2, "D", "https://backup.example.invalid", "viewer", "secret", {}};
    EXPECT_FALSE(library.save_source(&backup, 0, &duplicate));
    EXPECT_EQ(duplicate, a.id);
    ptv::SavedSource imported{0, 2, "E", "https://fresh.example.invalid", "viewer", "secret", {}};
    EXPECT_FALSE(library.save_source(&imported, a.fingerprint, &duplicate));
    EXPECT_EQ(duplicate, a.id);
    ASSERT_TRUE(library.save_source(&imported, 0, &duplicate));

    // Another source cannot be edited into the account either.
    other.username = "viewer";
    EXPECT_FALSE(library.save_source(&other, 0, &duplicate));
    EXPECT_EQ(duplicate, a.id);

    ptv::SavedSource list{0, 1, {}, "https://lists.example.invalid/one.m3u", {}, {}, {}};
    ASSERT_TRUE(library.save_source(&list));
    ptv::SavedSource same{0, 1, {}, "https://LISTS.example.invalid:443/one.m3u", {}, {}, {}};
    EXPECT_FALSE(library.save_source(&same, 0, &duplicate));
    EXPECT_EQ(duplicate, list.id);

    // A pair saved before this check keeps working.
    ASSERT_TRUE(run_sql("INSERT INTO sources VALUES(40,1,'Old twin',"
                        "'https://lists.example.invalid/one.m3u','','','',0)"));
    ASSERT_TRUE(library.close());
    ASSERT_TRUE(library.open(db_path));
    auto twin = row(library.sources(), 40);
    twin.name = "Renamed twin";
    twin.schedule = ptv::RefreshSchedule::manual;
    ASSERT_TRUE(library.save_source(&twin));
    EXPECT_EQ(row(library.sources(), 40).name, "Renamed twin");
}

TEST_F(SourceIdTest, AddressListKeepsHealthAndAnEnabledPrimary)
{
    ptv::Library library;
    ASSERT_TRUE(library.open(db_path));
    ptv::SavedSource panel{0, 2, "Panel", "https://one.example.invalid", "viewer", "secret", {}};
    ASSERT_TRUE(library.save_source(&panel));
    ASSERT_TRUE(library.save_account_info(panel.id, {1900000000, 2, 1800000000}));
    std::vector<ptv::SourceHost> hosts(3);
    hosts[0].url = "https://one.example.invalid";
    hosts[1].url = "HTTPS://Two.example.invalid:443/";
    hosts[2].url = "https://three.example.invalid";
    ASSERT_TRUE(library.save_hosts(panel.id, hosts));
    ptv::SourceHost health;
    health.url = "https://two.example.invalid";
    health.health = ptv::HostHealth::unhealthy;
    health.last_fail = 100;
    health.last_error = "Refused (403)";
    health.failures = 2;
    ASSERT_TRUE(library.save_host_health(panel.id, health));

    // Two moves to the top and becomes the address the source uses.
    std::swap(hosts[0], hosts[1]);
    hosts[2].flags = ptv::kHostRemoved;
    ASSERT_TRUE(library.save_hosts(panel.id, hosts));
    auto stored = row(library.sources(), panel.id);
    EXPECT_EQ(stored.url, "https://two.example.invalid");
    ASSERT_EQ(stored.hosts.size(), 3u);
    EXPECT_EQ(stored.hosts[0].health, ptv::HostHealth::unhealthy);
    EXPECT_EQ(stored.hosts[0].last_error, "Refused (403)");
    EXPECT_EQ(stored.hosts[0].failures, 2u);
    EXPECT_EQ(stored.hosts[2].flags, ptv::kHostRemoved);
    EXPECT_FALSE(stored.hosts[2].enabled);
    EXPECT_EQ(stored.fingerprint, panel.fingerprint);
    EXPECT_EQ(stored.account.checked_unix, 1800000000);

    // Turning the first one off moves the source to the next.
    hosts[0].enabled = false;
    ASSERT_TRUE(library.save_hosts(panel.id, hosts));
    EXPECT_EQ(row(library.sources(), panel.id).url, "https://one.example.invalid");
    EXPECT_EQ(row(library.sources(), panel.id).account.checked_unix, 1800000000);

    hosts[1].enabled = false;
    EXPECT_FALSE(library.save_hosts(panel.id, hosts));
    std::vector<ptv::SourceHost> many(17);
    for (std::size_t i = 0; i < many.size(); ++i)
        many[i].url = "https://host" + std::to_string(i) + ".example.invalid";
    EXPECT_FALSE(library.save_hosts(panel.id, many));
    many.resize(1);
    many[0].url = "ftp://host.example.invalid";
    EXPECT_FALSE(library.save_hosts(panel.id, many));
    ptv::SavedSource list{0, 1, {}, "https://lists.example.invalid/one.m3u", {}, {}, {}};
    ASSERT_TRUE(library.save_source(&list));
    many[0].url = "https://lists.example.invalid/two.m3u";
    EXPECT_FALSE(library.save_hosts(list.id, many));

    // Editing the primary in the form replaces it in place and keeps the backups.
    stored = row(library.sources(), panel.id);
    stored.url = "https://edited.example.invalid";
    ASSERT_TRUE(library.save_source(&stored));
    ASSERT_EQ(stored.hosts.size(), 3u);
    EXPECT_EQ(stored.hosts[0].url, "https://two.example.invalid");
    EXPECT_FALSE(stored.hosts[0].enabled);
    EXPECT_EQ(stored.hosts[1].url, "https://edited.example.invalid");
    EXPECT_EQ(stored.url, "https://edited.example.invalid");
    // Typing a backup's address merges it into the primary's slot.
    stored.url = "https://two.example.invalid";
    ASSERT_TRUE(library.save_source(&stored));
    ASSERT_EQ(stored.hosts.size(), 2u);
    EXPECT_EQ(stored.hosts[0].url, "https://two.example.invalid");
    EXPECT_TRUE(stored.hosts[0].enabled);
    EXPECT_EQ(stored.url, "https://two.example.invalid");
    EXPECT_EQ(stored.fingerprint, panel.fingerprint);
}

TEST_F(SourceIdTest, AnOlderBuildStillFindsThePinLocksAfterThePrimaryAddressChanges)
{
    ptv::Library library;
    ASSERT_TRUE(library.open(db_path));
    ptv::SavedSource panel{0, 2, "Panel", "https://one.example.invalid", "viewer", "secret", {}};
    ASSERT_TRUE(library.save_source(&panel));
    ASSERT_TRUE(library.set_category_rule(panel.fingerprint, "Locked", 1));
    ASSERT_TRUE(library.set_category_rule(panel.fingerprint, "Kids", 2));
    const auto older = [](const char *url)
    { return iptv::XtreamSourceId({url, "viewer", "secret"}); };
    const std::map<std::string, int> locked{{"Locked", 1}};
    // The address list moves the primary: PIN locks only, under the key an older build derives.
    std::vector<ptv::SourceHost> hosts(2);
    hosts[0].url = "https://two.example.invalid";
    hosts[1].url = "https://one.example.invalid";
    ASSERT_TRUE(library.save_hosts(panel.id, hosts));
    EXPECT_EQ(library.category_rules(older("https://two.example.invalid")), locked);
    EXPECT_EQ(library.category_rules(panel.fingerprint).size(), 2u);
    EXPECT_EQ(row(library.sources(), panel.id).fingerprint, panel.fingerprint);
    // The form's save path too.
    auto stored = row(library.sources(), panel.id);
    stored.url = "https://three.example.invalid";
    ASSERT_TRUE(library.save_source(&stored));
    EXPECT_EQ(library.category_rules(older("https://three.example.invalid")), locked);
    // Back on the first address the keys match: nothing more is written.
    const auto before = number("SELECT count(*) FROM category_rules");
    stored.url = "https://one.example.invalid";
    ASSERT_TRUE(library.save_source(&stored));
    EXPECT_EQ(stored.url, "https://one.example.invalid");
    EXPECT_EQ(number("SELECT count(*) FROM category_rules"), before);
    EXPECT_EQ(before, 4);
}

TEST_F(SourceIdTest, AJunkAddressRowLeavesTheSlotLoaded)
{
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(db_path));
        ptv::SavedSource slot{3, 2, {}, "https://panel.example.invalid", "viewer", "secret", {}};
        ASSERT_TRUE(library.save_source(&slot));
    }
    ASSERT_TRUE(run_sql("INSERT INTO source_hosts(source,url,position,enabled,flags,health) "
                        "VALUES(3,'not an address',7,1,99,2)"));
    ptv::Library library;
    ASSERT_TRUE(library.open(db_path));
    const auto slot = row(library.sources(), 3);
    EXPECT_EQ(slot.url, "https://panel.example.invalid");
    EXPECT_EQ(slot.username, "viewer");
    ASSERT_EQ(slot.hosts.size(), 2u);
    EXPECT_EQ(slot.hosts[0].url, "https://panel.example.invalid");
}
// A profile from 01.000.120 opened by this build keys everything as that release did.
TEST_F(SourceIdTest, ALegacyProfileKeepsTheSameIdsInTheInterface)
{
    host::reset();
    host::set_network(false, "");
    ASSERT_TRUE(legacy::write_library(directory + "/prosperotv-library.sqlite3"));
    const std::pair<std::int64_t, std::pair<const char *, std::uint64_t>> caches[] = {
        {2, {"prosperotv-custom-catalog.sqlite3", legacy::playlist_id()}},
        {3, {"prosperotv-xtream-catalog.sqlite3", legacy::xtream_id()}},
        {4, {"prosperotv-source-4.sqlite3", legacy::portal_id()}},
        {5, {"prosperotv-source-5.sqlite3", legacy::tuner_id()}}};
    for (const auto &[id, cache] : caches)
        ASSERT_EQ(iptv::SaveCatalog(directory + "/" + cache.first,
                                    iptv::ParseExtendedM3u("#EXTM3U\n#EXTINF:-1,Channel\n"
                                                           "https://stream.example.invalid/1.ts\n",
                                                           cache.second)),
                  iptv::StoreStatus::ok);
    {
        ptv::Model model(directory);
        ASSERT_TRUE(opened(model));
        for (const auto &[id, cache] : caches)
        {
            model.use_saved_source(id);
            ASSERT_TRUE(list_shown(model));
            for (int i = 0; i < 400 && model.refreshing(); ++i)
                model.poll();
            ASSERT_EQ(model.selected_source_id(), id);
            ASSERT_NE(model.saved_source(id), nullptr);
            EXPECT_EQ(model.saved_source(id)->fingerprint, cache.second) << id;
            EXPECT_TRUE(model.has_catalog()) << id;
            const auto rows = model.home_items();
            ASSERT_EQ(rows[0].size(), 1u) << id;
            EXPECT_EQ(rows[0][0].id, "vod:" + std::to_string(cache.second) + ":0:" +
                                         std::to_string(id));
            EXPECT_EQ(rows[0][0].position_us, 600000000u) << id;
            EXPECT_TRUE(model.category_hidden("Hidden")) << id;
        }
        EXPECT_EQ(model.category_rule("Locked"), 0); // the tuner has none
        model.use_saved_source(3);
        ASSERT_TRUE(list_shown(model));
        EXPECT_EQ(model.category_rule("Locked"), 1);
        model.close();
    }
    host::reset();
}

// Every name a build before SourcePaths saved, as fa44ad4's cache_path and vod_cache_file wrote
// them: no file is renamed.
TEST(SourcePaths, ReproducesEveryNameSavedToday)
{
    using K = iptv::SourceKind;
    const struct
    {
        std::int64_t row;
        K kind;
        const char *catalog;
    } catalogs[] = {
        {1, K::BuiltIn, "prosperotv-catalog.sqlite3"},
        {1, K::Custom, "prosperotv-custom-catalog.sqlite3"},
        {1, K::Xtream, "prosperotv-xtream-catalog.sqlite3"},
        {1, K::Portal, "prosperotv-source-4.sqlite3"},
        {1, K::HDHomeRun, "prosperotv-source-1.sqlite3"},
        {1, K::Tvheadend, "prosperotv-source-1.sqlite3"},
        {2, K::BuiltIn, "prosperotv-catalog.sqlite3"},
        {2, K::Custom, "prosperotv-custom-catalog.sqlite3"},
        {2, K::Xtream, "prosperotv-xtream-catalog.sqlite3"},
        {2, K::Portal, "prosperotv-source-4.sqlite3"},
        {2, K::HDHomeRun, "prosperotv-source-2.sqlite3"},
        {2, K::Tvheadend, "prosperotv-source-2.sqlite3"},
        {3, K::BuiltIn, "prosperotv-catalog.sqlite3"},
        {3, K::Custom, "prosperotv-custom-catalog.sqlite3"},
        {3, K::Xtream, "prosperotv-xtream-catalog.sqlite3"},
        {3, K::Portal, "prosperotv-source-4.sqlite3"},
        {3, K::HDHomeRun, "prosperotv-source-3.sqlite3"},
        {3, K::Tvheadend, "prosperotv-source-3.sqlite3"},
        {4, K::BuiltIn, "prosperotv-source-4.sqlite3"},
        {4, K::Custom, "prosperotv-source-4.sqlite3"},
        {4, K::Xtream, "prosperotv-source-4.sqlite3"},
        {4, K::Portal, "prosperotv-source-4.sqlite3"},
        {4, K::HDHomeRun, "prosperotv-source-4.sqlite3"},
        {4, K::Tvheadend, "prosperotv-source-4.sqlite3"},
        {5, K::BuiltIn, "prosperotv-source-5.sqlite3"},
        {5, K::Custom, "prosperotv-source-5.sqlite3"},
        {5, K::Xtream, "prosperotv-source-5.sqlite3"},
        {5, K::Portal, "prosperotv-source-5.sqlite3"},
        {5, K::HDHomeRun, "prosperotv-source-5.sqlite3"},
        {5, K::Tvheadend, "prosperotv-source-5.sqlite3"},
        {6, K::BuiltIn, "prosperotv-source-6.sqlite3"},
        {6, K::Custom, "prosperotv-source-6.sqlite3"},
        {6, K::Xtream, "prosperotv-source-6.sqlite3"},
        {6, K::Portal, "prosperotv-source-6.sqlite3"},
        {6, K::HDHomeRun, "prosperotv-source-6.sqlite3"},
        {6, K::Tvheadend, "prosperotv-source-6.sqlite3"},
    };
    for (const auto &[row, kind, catalog] : catalogs)
        EXPECT_EQ(ptv::SourcePaths::of("/cache", row, kind).catalog,
                  std::string("/cache/") + catalog)
            << row << " " << static_cast<int>(kind);
    // Each row with its own kind: the guide, checks, films, shows, one show's episodes ("Show").
    const struct
    {
        std::int64_t row;
        K kind;
        std::array<const char *, 7> names;
    } files[] = {
        {1,
         K::BuiltIn,
         {"prosperotv-catalog.sqlite3", "prosperotv-catalog.sqlite3.guide.sqlite3",
          "prosperotv-catalog.sqlite3.checks.sqlite3",
          "prosperotv-catalog.sqlite3.vod-0-4851801424089908099.sqlite3",
          "prosperotv-catalog.sqlite3.vod-1-4851801424089908099.sqlite3",
          "prosperotv-catalog.sqlite3.vod-1-4851929449835066742.sqlite3",
          "prosperotv-catalog.sqlite3."}},
        {2,
         K::Custom,
         {"prosperotv-custom-catalog.sqlite3", "prosperotv-custom-catalog.sqlite3.guide.sqlite3",
          "prosperotv-custom-catalog.sqlite3.checks.sqlite3",
          "prosperotv-custom-catalog.sqlite3.vod-0-4851801424089908099.sqlite3",
          "prosperotv-custom-catalog.sqlite3.vod-1-4851801424089908099.sqlite3",
          "prosperotv-custom-catalog.sqlite3.vod-1-4851929449835066742.sqlite3",
          "prosperotv-custom-catalog.sqlite3."}},
        {3,
         K::Xtream,
         {"prosperotv-xtream-catalog.sqlite3", "prosperotv-xtream-catalog.sqlite3.guide.sqlite3",
          "prosperotv-xtream-catalog.sqlite3.checks.sqlite3",
          "prosperotv-xtream-catalog.sqlite3.vod-0-4851801424089908099.sqlite3",
          "prosperotv-xtream-catalog.sqlite3.vod-1-4851801424089908099.sqlite3",
          "prosperotv-xtream-catalog.sqlite3.vod-1-4851929449835066742.sqlite3",
          "prosperotv-xtream-catalog.sqlite3."}},
        {4,
         K::Portal,
         {"prosperotv-source-4.sqlite3", "prosperotv-source-4.sqlite3.guide.sqlite3",
          "prosperotv-source-4.sqlite3.checks.sqlite3",
          "prosperotv-source-4.sqlite3.vod-0-4851801424089908099.sqlite3",
          "prosperotv-source-4.sqlite3.vod-1-4851801424089908099.sqlite3",
          "prosperotv-source-4.sqlite3.vod-1-4851929449835066742.sqlite3",
          "prosperotv-source-4.sqlite3."}},
        {5,
         K::HDHomeRun,
         {"prosperotv-source-5.sqlite3", "prosperotv-source-5.sqlite3.guide.sqlite3",
          "prosperotv-source-5.sqlite3.checks.sqlite3",
          "prosperotv-source-5.sqlite3.vod-0-4851801424089908099.sqlite3",
          "prosperotv-source-5.sqlite3.vod-1-4851801424089908099.sqlite3",
          "prosperotv-source-5.sqlite3.vod-1-4851929449835066742.sqlite3",
          "prosperotv-source-5.sqlite3."}},
        {6,
         K::Tvheadend,
         {"prosperotv-source-6.sqlite3", "prosperotv-source-6.sqlite3.guide.sqlite3",
          "prosperotv-source-6.sqlite3.checks.sqlite3",
          "prosperotv-source-6.sqlite3.vod-0-4851801424089908099.sqlite3",
          "prosperotv-source-6.sqlite3.vod-1-4851801424089908099.sqlite3",
          "prosperotv-source-6.sqlite3.vod-1-4851929449835066742.sqlite3",
          "prosperotv-source-6.sqlite3."}},
    };
    for (const auto &[row, kind, names] : files)
    {
        const auto paths = ptv::SourcePaths::of("/cache", row, kind);
        const std::array<std::string, 7> made = {paths.catalog,
                                                 paths.guide,
                                                 paths.checks,
                                                 paths.vod(ptv::VodKind::movies, {}),
                                                 paths.vod(ptv::VodKind::series, {}),
                                                 paths.vod(ptv::VodKind::series, "Show"),
                                                 paths.prefix()};
        for (std::size_t i = 0; i < made.size(); ++i)
            EXPECT_EQ(made[i], std::string("/cache/") + names[i]) << row << " " << i;
    }
}

TEST(SourcePaths, PrefixNeverMatchesANeighbour)
{
    using K = iptv::SourceKind;
    const auto one = ptv::SourcePaths::of("/cache", 1, K::HDHomeRun);
    const auto twelve = ptv::SourcePaths::of("/cache", 12, K::HDHomeRun);
    EXPECT_EQ(one.prefix(), "/cache/prosperotv-source-1.sqlite3.");
    for (const auto &name : {twelve.catalog, twelve.guide, twelve.checks,
                             twelve.vod(ptv::VodKind::movies, {}), twelve.prefix()})
        EXPECT_FALSE(name.starts_with(one.prefix())) << name;
    for (const auto &name : {one.guide, one.checks, one.vod(ptv::VodKind::series, "Show")})
        EXPECT_TRUE(name.starts_with(one.prefix())) << name;
    EXPECT_FALSE(one.catalog.starts_with(twelve.prefix()));
}

// Before SourcePaths, remove_source named row 1's files as the Xtream slot's. Row 1 is never
// removed, so no file was ever lost that way; SourcePaths names it as the refresh does.
TEST_F(SourceIdTest, RowOneIsNeverRemovedSoItsOldXtreamNameNeverMattered)
{
    host::reset();
    host::set_network(false, "");
    EXPECT_EQ(ptv::SourcePaths::of(directory, 1, iptv::SourceKind::BuiltIn).catalog,
              directory + "/prosperotv-catalog.sqlite3");
    for (const char *file : {"prosperotv-catalog.sqlite3", "prosperotv-xtream-catalog.sqlite3"})
        std::ofstream(directory + "/" + file) << "cache";
    {
        ptv::Model model(directory);
        ASSERT_TRUE(opened(model));
        EXPECT_FALSE(model.remove_source(1));
        model.close();
    }
    EXPECT_TRUE(std::filesystem::exists(directory + "/prosperotv-catalog.sqlite3"));
    EXPECT_TRUE(std::filesystem::exists(directory + "/prosperotv-xtream-catalog.sqlite3"));
    host::reset();
}
} // namespace
