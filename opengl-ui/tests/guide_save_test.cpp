// ProsperoTV - Saving the guide beside the old file and swapping it in.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "io_vfs.hpp"
#include "tv/guide.hpp"
#include "iptv_store.h"
#include <gtest/gtest.h>
#include <sqlite3.h>
#include <sys/wait.h>
#include <unistd.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace
{
namespace fs = std::filesystem;
constexpr std::uint64_t kSource = 42;

class GuideSaveTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        char pattern[] = "/tmp/prosperotv-guide-save-XXXXXX";
        dir = mkdtemp(pattern);
        path = dir + "/list.sqlite3.guide.sqlite3";
    }
    void TearDown() override
    {
        fs::remove_all(dir);
    }
    // More rows than SQLite's page cache holds: a save spills to its file before the commit.
    static ptv::Guide guide(const std::string &title, std::size_t rows = 20000)
    {
        ptv::Guide made;
        made.source_id = kSource;
        made.saved_unix = 1000;
        for (std::size_t i = 0; i < rows; ++i)
            made.channels["channel-" + std::to_string(i % 50)].push_back(
                {static_cast<std::int64_t>(1000000 + i * 60),
                 static_cast<std::int64_t>(1000060 + i * 60), title + std::to_string(i),
                 std::string(200, 'd'), {}});
        made.sort();
        return made;
    }
    std::string bytes() const
    {
        std::ifstream file(path, std::ios::binary);
        return {std::istreambuf_iterator<char>(file), {}};
    }
    // The file, its contents and when it was last written.
    struct Snapshot
    {
        std::string contents;
        fs::file_time_type written;
        bool operator==(const Snapshot &) const = default;
    };
    Snapshot snapshot() const
    {
        return {bytes(), fs::last_write_time(path)};
    }
    // Only the guide itself: no new file, journal or backup beside it.
    std::vector<std::string> files() const
    {
        std::vector<std::string> names;
        for (const auto &entry : fs::directory_iterator(dir))
            names.push_back(entry.path().filename().string());
        std::sort(names.begin(), names.end());
        return names;
    }
    void expect_guide(const std::string &title, std::size_t rows = 20000) const
    {
        ptv::Guide loaded;
        ASSERT_TRUE(loaded.load(path, kSource));
        EXPECT_EQ(loaded.count(), rows);
        ASSERT_FALSE(loaded.programmes("channel-0").empty());
        EXPECT_EQ(loaded.programmes("channel-0")[0].title, title + "0");
    }
    // How often a whole save asks whether it is cancelled.
    std::size_t questions(const ptv::Guide &saved) const
    {
        Cancel count;
        EXPECT_TRUE(saved.save(dir + "/count.sqlite3", &count.control));
        fs::remove(dir + "/count.sqlite3");
        return count.asked;
    }
    struct Cancel
    {
        std::size_t asked = 0, at = 0;
        std::uint64_t writes = 0; // io_vfs's, when it said yes
        bool kill = false;
        iptv::StoreControl control{[](void *self)
                                   {
                                       auto &cancel = *static_cast<Cancel *>(self);
                                       if (++cancel.asked == cancel.at)
                                       {
                                           if (cancel.kill)
                                               _exit(9);
                                           cancel.writes = io_vfs::counts.writes;
                                       }
                                       return cancel.at != 0 && cancel.asked >= cancel.at;
                                   },
                                   this};
    };
    // An older version wrote the guide in place, and was killed: its journal is beside it.
    void older_version_killed() const
    {
        const pid_t child = fork();
        ASSERT_GE(child, 0);
        if (child == 0)
        {
            sqlite3 *db = nullptr;
            sqlite3_open(path.c_str(), &db);
            sqlite3_exec(db,
                         "PRAGMA cache_size=8;BEGIN IMMEDIATE;DELETE FROM programmes;"
                         "INSERT INTO programmes SELECT 'x',1,2,'Half',zeroblob(300),'' FROM "
                         "(WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n LIMIT "
                         "5000) SELECT i FROM n);",
                         nullptr, nullptr, nullptr);
            _exit(9);
        }
        int status = 0;
        ASSERT_EQ(waitpid(child, &status, 0), child);
        ASSERT_TRUE(fs::exists(path + "-journal"));
    }
    const std::vector<std::string> alone{"list.sqlite3.guide.sqlite3"};
    std::string dir, path;
};

// The reported hang: a cancel rolled the live file back, which took minutes on the console.
TEST_F(GuideSaveTest, ACancelAtAnyStageReturnsAtOnceAndKeepsTheOldGuide)
{
    ASSERT_TRUE(guide("Old").save(path));
    const auto fresh = guide("New");
    const auto asked = questions(fresh);
    ASSERT_GT(asked, 20u);
    const auto before = snapshot();
    for (const std::size_t at : {std::size_t{1}, asked / 4, asked / 2, asked - 1})
    {
        io_vfs::Scope io;
        Cancel cancel;
        cancel.at = at;
        bool journal = false;
        EXPECT_FALSE(fresh.save(path, &cancel.control,
                                {[&] { journal = journal || fs::exists(path + "-journal"); }, {}, {}}))
            << at;
        EXPECT_EQ(io_vfs::counts.writes, cancel.writes) << at; // nothing undone
        EXPECT_FALSE(journal) << at;
        EXPECT_TRUE(snapshot() == before) << at;
        EXPECT_EQ(files(), alone) << at;
        expect_guide("Old");
    }
    // At the swap: the new file is whole, and still goes.
    bool swapped = false;
    EXPECT_FALSE(fresh.save(path, nullptr,
                            {{},
                             [&]
                             {
                                 swapped = fs::exists(path + ".new");
                                 return false;
                             },
                             {}}));
    EXPECT_TRUE(swapped);
    Cancel late;
    EXPECT_FALSE(fresh.save(path, &late.control,
                            {{},
                             [&]
                             {
                                 late.at = late.asked + 1; // cancelled while it waited
                                 return true;
                             },
                             {}}));
    EXPECT_TRUE(snapshot() == before);
    EXPECT_EQ(files(), alone);
    expect_guide("Old");
    ASSERT_TRUE(fresh.save(path));
    expect_guide("New");
    EXPECT_EQ(files(), alone);
}

// A kill mid-save leaves a partial new file (and perhaps its journal); the old guide stands.
TEST_F(GuideSaveTest, AKillMidSaveKeepsTheOldGuideAndTheNextSaveCleansUp)
{
    ASSERT_TRUE(guide("Old").save(path));
    const auto fresh = guide("New");
    const auto asked = questions(fresh);
    const pid_t child = fork();
    ASSERT_GE(child, 0);
    if (child == 0)
    {
        Cancel kill;
        kill.at = asked / 2;
        kill.kill = true;
        (void)fresh.save(path, &kill.control);
        _exit(0);
    }
    int status = 0;
    ASSERT_EQ(waitpid(child, &status, 0), child);
    ASSERT_TRUE(WIFEXITED(status));
    ASSERT_EQ(WEXITSTATUS(status), 9);
    EXPECT_FALSE(fs::exists(path + "-journal"));
    ASSERT_TRUE(fs::exists(path + ".new"));
    std::ofstream(path + ".new-journal", std::ios::binary) << std::string(4096, 'j');
    expect_guide("Old");
    ASSERT_TRUE(fresh.save(path));
    EXPECT_EQ(files(), alone);
    expect_guide("New");
}

// A kill between the renames of a swap: the old guide is read from where it was put aside.
TEST_F(GuideSaveTest, AKillMidSwapKeepsTheOldGuide)
{
    ASSERT_TRUE(guide("Old").save(path));
    ASSERT_TRUE(guide("New").save(dir + "/other"));
    fs::rename(path, path + ".bak");
    fs::rename(dir + "/other", path + ".new");
    expect_guide("Old");
    EXPECT_FALSE(fs::exists(path + ".bak"));
    ASSERT_TRUE(guide("Newer").save(path));
    EXPECT_EQ(files(), alone);
    expect_guide("Newer");
}

// A kill after the new file took the name, before the backup went: the backup is removed.
TEST_F(GuideSaveTest, ABackupLeftAfterASwapIsRemoved)
{
    ASSERT_TRUE(guide("Old").save(path + ".bak"));
    std::ofstream(path + ".bak-journal", std::ios::binary) << std::string(4096, 'j');
    ASSERT_TRUE(guide("New").save(dir + "/other"));
    fs::rename(dir + "/other", path);
    expect_guide("New");
    EXPECT_EQ(files(), alone);
    // A list read with its file's turn held removes its own, once the list reads.
    const auto list = dir + "/list.sqlite3";
    const auto save = [&](const char *name)
    {
        iptv::Catalog catalog;
        iptv::Channel channel;
        channel.id = name;
        channel.name = name;
        channel.url = "http://stream.invalid/a";
        EXPECT_TRUE(catalog.Add(channel));
        return iptv::SaveCatalog(list, catalog);
    };
    ASSERT_EQ(save("Old"), iptv::StoreStatus::ok);
    fs::copy_file(list, dir + "/old");
    ASSERT_EQ(save("New"), iptv::StoreStatus::ok);
    fs::rename(dir + "/old", list + ".bak");
    std::ofstream(list + ".bak-journal", std::ios::binary) << std::string(4096, 'j');
    iptv::Catalog loaded;
    ASSERT_EQ(iptv::LoadCatalog(list, &loaded), iptv::StoreStatus::ok);
    EXPECT_TRUE(fs::exists(list + ".bak")); // no turn: left alone
    ASSERT_EQ(iptv::LoadCatalog(list, &loaded, {.remove_backup = true}), iptv::StoreStatus::ok);
    EXPECT_EQ(loaded[0].name, "New");
    EXPECT_FALSE(fs::exists(list + ".bak"));
    EXPECT_FALSE(fs::exists(list + ".bak-journal"));
    // A list that does not read keeps its backup, which takes its place.
    ASSERT_EQ(save("Old"), iptv::StoreStatus::ok);
    fs::copy_file(list, list + ".bak");
    std::ofstream(list, std::ios::binary | std::ios::trunc) << std::string(8192, 'x');
    ASSERT_EQ(iptv::LoadCatalog(list, &loaded, {.remove_backup = true}), iptv::StoreStatus::ok);
    EXPECT_EQ(loaded[0].name, "Old");
}

// The swap deletes the old file once the turn at the file is given back.
TEST_F(GuideSaveTest, TheOldFileIsDeletedAfterTheFileIsGivenBack)
{
    ASSERT_TRUE(guide("Old").save(path));
    bool aside = false;
    ASSERT_TRUE(guide("New").save(path, nullptr,
                                  {{}, [] { return true; },
                                   [&] { aside = fs::exists(path + ".bak"); }}));
    EXPECT_TRUE(aside);
    EXPECT_EQ(files(), alone);
}

// A kill in a swap after the old file and an older version's journal were put aside: both come
// back together, and the guide is downloaded again, never read without its journal.
TEST_F(GuideSaveTest, AKillMidSwapBringsBackTheBackupWithItsJournal)
{
    ASSERT_TRUE(guide("Old").save(path));
    ASSERT_NO_FATAL_FAILURE(older_version_killed());
    fs::rename(path, path + ".bak");
    fs::rename(path + "-journal", path + ".bak-journal");
    ASSERT_TRUE(guide("New").save(dir + "/other"));
    fs::rename(dir + "/other", path + ".new");
    ptv::Guide loaded;
    EXPECT_FALSE(loaded.load(path, kSource));
    EXPECT_TRUE(fs::exists(path));
    EXPECT_TRUE(fs::exists(path + "-journal"));
    EXPECT_FALSE(fs::exists(path + ".bak-journal"));
    ASSERT_TRUE(guide("Newer").save(path));
    EXPECT_EQ(files(), alone);
    expect_guide("Newer");
}

// An older version wrote the guide in place and was killed: its journal is still beside it.
TEST_F(GuideSaveTest, AnOlderVersionsJournalIsNeitherRolledBackNorApplied)
{
    ASSERT_TRUE(guide("Old").save(path));
    ASSERT_NO_FATAL_FAILURE(older_version_killed());
    ASSERT_TRUE(fs::exists(path + "-journal"));
    {
        // As the old build found it: a read-only open cannot roll it back, and fails.
        sqlite3 *db = nullptr;
        ASSERT_EQ(sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr), SQLITE_OK);
        EXPECT_NE(sqlite3_exec(db, "SELECT count(*) FROM info", nullptr, nullptr, nullptr),
                  SQLITE_OK);
        EXPECT_EQ(sqlite3_extended_errcode(db), SQLITE_READONLY_ROLLBACK);
        sqlite3_close(db);
    }
    const auto journal = fs::file_size(path + "-journal");
    io_vfs::Scope io;
    ptv::Guide loaded;
    EXPECT_FALSE(loaded.load(path, kSource)); // downloaded again
    EXPECT_EQ(fs::file_size(path + "-journal"), journal);
    ASSERT_TRUE(guide("New").save(path));
    for (const auto &name : io_vfs::opened)
        EXPECT_EQ(name.find("-journal"), std::string::npos) << name;
    EXPECT_EQ(files(), alone);
    expect_guide("New");
}

TEST_F(GuideSaveTest, AFullDriveKeepsTheOldGuide)
{
    ASSERT_TRUE(guide("Old").save(path));
    const auto before = snapshot();
    const auto fresh = guide("New");
    std::uint64_t total = 0;
    {
        io_vfs::Scope io;
        ASSERT_TRUE(fresh.save(dir + "/count.sqlite3"));
        total = io_vfs::counts.writes + io_vfs::counts.syncs;
        fs::remove(dir + "/count.sqlite3");
    }
    ASSERT_GT(total, 10u);
    for (const std::uint64_t at :
         {std::uint64_t{1}, total / 4, total / 2, total * 3 / 4, total - 1, total})
    {
        io_vfs::Scope io;
        io_vfs::fail_from = at;
        EXPECT_FALSE(fresh.save(path)) << at;
        io_vfs::fail_from = 0;
        EXPECT_EQ(std::count(io_vfs::opened.begin(), io_vfs::opened.end(), path), 0) << at;
        EXPECT_TRUE(snapshot() == before) << at;
        EXPECT_EQ(files(), alone) << at;
        expect_guide("Old");
    }
}

// Whoever reads the old file while the new one is swapped in reads it to the end.
TEST_F(GuideSaveTest, AReaderOpenDuringTheSwapKeepsReading)
{
    ASSERT_TRUE(guide("Old").save(path));
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr), SQLITE_OK);
    sqlite3_stmt *rows = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(db, "SELECT title FROM programmes", -1, &rows, nullptr),
              SQLITE_OK);
    std::size_t read = 0, old = 0;
    const auto step = [&]
    {
        const bool row = sqlite3_step(rows) == SQLITE_ROW;
        if (row)
        {
            ++read;
            old += std::string_view(reinterpret_cast<const char *>(sqlite3_column_text(rows, 0)))
                       .starts_with("Old");
        }
        return row;
    };
    for (int i = 0; i < 10; ++i)
        ASSERT_TRUE(step());
    ASSERT_TRUE(guide("New").save(path));
    while (step())
    {
    }
    sqlite3_finalize(rows);
    sqlite3_close(db);
    EXPECT_EQ(read, 20000u);
    EXPECT_EQ(old, 20000u);
    EXPECT_EQ(files(), alone);
    expect_guide("New");
}
} // namespace
