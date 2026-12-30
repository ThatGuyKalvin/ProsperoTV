// ProsperoTV - Saving an on-demand list, its details and its summary as one file.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "io_vfs.hpp"
#include "iptv_store.h"
#include "tv/vod.hpp"
#include <gtest/gtest.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace
{
// The renames and removals of a swap, so a test can stop the process at one or fail a rename.
int crash_at = 0, steps = 0;
const char *fail_rename_from = nullptr;
void step()
{
    if (++steps == crash_at)
        _exit(9);
}
} // namespace
extern "C" int rename(const char *from, const char *to) noexcept
{
    step();
    if (fail_rename_from && std::strcmp(from, fail_rename_from) == 0)
    {
        errno = EIO;
        return -1;
    }
    return renameat(AT_FDCWD, from, AT_FDCWD, to);
}
extern "C" int remove(const char *path) noexcept
{
    step();
    if (unlinkat(AT_FDCWD, path, 0) == 0)
        return 0;
    return errno == EISDIR || errno == EPERM ? unlinkat(AT_FDCWD, path, AT_REMOVEDIR) : -1;
}

namespace
{
class VodSaveTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        char pattern[] = "/tmp/prosperotv-vod-save-XXXXXX";
        dir = mkdtemp(pattern);
        path = dir + "/list.sqlite3";
    }
    void TearDown() override
    {
        std::filesystem::remove_all(dir);
    }
    static std::string id(unsigned index)
    {
        return "title-" + std::to_string(index);
    }
    static iptv::Catalog list(unsigned titles, std::uint64_t source = 7)
    {
        iptv::Catalog catalog;
        catalog.source_id = source;
        for (unsigned i = 0; i < titles; ++i)
        {
            iptv::Channel item;
            item.source_id = source;
            item.id = id(i);
            item.name = "Title " + std::to_string(titles - i);
            item.url = "http://provider.invalid/" + std::to_string(i) + ".mkv";
            if (i % 5 != 4)
                item.tvg_logo = "https://image.invalid/" + std::to_string(i) + ".jpg";
            item.group_title = "Group " + std::to_string(i % 3);
            item.adult = i % 7 == 0;
            item.media_kind = iptv::MediaKind::movie;
            item.source_line = 1000 + i;
            EXPECT_TRUE(catalog.Add(item));
        }
        return catalog;
    }
    // Every kind of entry: the list picture alone, texts, another picture, none, no entry.
    static ptv::VodMetadata details(const iptv::Catalog &catalog)
    {
        ptv::VodMetadata metadata;
        for (unsigned i = 0; i < catalog.size(); ++i)
        {
            ptv::VodDetails item;
            item.poster = catalog[i].tvg_logo;
            switch (i % 8)
            {
            case 1:
                item = {"Plot é", "Cast", "Drama", "2020", "7.5", item.poster, true};
                break;
            case 2:
                item.poster = "https://image.invalid/other.jpg";
                break;
            case 3:
                item.poster.clear();
                break;
            case 4:
                item.rating = "6";
                break;
            case 5:
                item.complete = true;
                break;
            case 6:
                continue;
            default:
                break;
            }
            metadata.emplace(id(i), std::move(item));
        }
        return metadata;
    }
    static void expect_same(const ptv::VodDetails &a, const ptv::VodDetails &b)
    {
        EXPECT_EQ(a.plot, b.plot);
        EXPECT_EQ(a.cast, b.cast);
        EXPECT_EQ(a.genre, b.genre);
        EXPECT_EQ(a.year, b.year);
        EXPECT_EQ(a.rating, b.rating);
        EXPECT_EQ(a.poster, b.poster);
        EXPECT_EQ(a.complete, b.complete);
    }
    void expect_saved(const iptv::Catalog &catalog, const ptv::VodMetadata &metadata)
    {
        iptv::Catalog loaded;
        ASSERT_EQ(iptv::LoadCatalog(path, &loaded), iptv::StoreStatus::ok);
        ASSERT_EQ(loaded.size(), catalog.size());
        EXPECT_EQ(loaded.source_id, catalog.source_id);
        const auto read = ptv::load_vod_metadata(path, loaded);
        const auto of = [](const ptv::VodMetadata &all, const std::string &title)
        {
            const auto found = all.find(title);
            return found == all.end() ? ptv::VodDetails{} : found->second;
        };
        for (std::size_t i = 0; i < catalog.size(); ++i)
        {
            SCOPED_TRACE(i);
            EXPECT_EQ(loaded[i].id, catalog[i].id);
            EXPECT_EQ(loaded[i].name, catalog[i].name);
            EXPECT_EQ(loaded[i].tvg_logo, catalog[i].tvg_logo);
            EXPECT_EQ(loaded[i].adult, catalog[i].adult);
            EXPECT_EQ(loaded[i].source_line, catalog[i].source_line);
            expect_same(of(read, std::string(catalog[i].id)),
                        of(metadata, std::string(catalog[i].id)));
        }
        const auto want = ptv::vod_summary(loaded, 0);
        const auto have = ptv::load_vod_summary(path);
        ASSERT_TRUE(have.valid);
        EXPECT_EQ(have.titles, want.titles);
        EXPECT_EQ(have.source_id, catalog.source_id);
        EXPECT_GT(have.saved_unix, 0u);
        ASSERT_EQ(have.categories.size(), want.categories.size());
        for (std::size_t i = 0; i < want.categories.size(); ++i)
        {
            EXPECT_EQ(have.categories[i].name, want.categories[i].name);
            EXPECT_EQ(have.categories[i].titles, want.categories[i].titles);
            EXPECT_EQ(have.categories[i].adult, want.categories[i].adult);
        }
    }
    void sql(const std::string &text)
    {
        sqlite3 *db = nullptr;
        ASSERT_EQ(sqlite3_open(path.c_str(), &db), SQLITE_OK);
        EXPECT_EQ(sqlite3_exec(db, text.c_str(), nullptr, nullptr, nullptr), SQLITE_OK)
            << sqlite3_errmsg(db);
        sqlite3_close(db);
    }
    std::int64_t number(const char *query)
    {
        sqlite3 *db = nullptr;
        sqlite3_stmt *stmt = nullptr;
        std::int64_t value = -1;
        if (sqlite3_open(path.c_str(), &db) == SQLITE_OK &&
            sqlite3_prepare_v2(db, query, -1, &stmt, nullptr) == SQLITE_OK &&
            sqlite3_step(stmt) == SQLITE_ROW)
            value = sqlite3_column_int64(stmt, 0);
        sqlite3_finalize(stmt);
        sqlite3_close(db);
        return value;
    }
    // As the app wrote it before: every title in a table keyed by its id.
    void save_old_format(const iptv::Catalog &catalog)
    {
        ASSERT_EQ(iptv::SaveCatalog(path, catalog), iptv::StoreStatus::ok);
        sql("CREATE TABLE vod_details(id TEXT PRIMARY KEY,plot TEXT,cast_names TEXT,genre TEXT,"
            "year TEXT,rating TEXT,poster TEXT,complete INTEGER);"
            "INSERT INTO vod_details VALUES('title-1','Old plot','Cast','Drama','2001','8','',1),"
            "('title-0','','','','','','https://image.invalid/0.jpg',0)");
    }
    std::string bytes() const
    {
        std::ifstream file(path, std::ios::binary);
        return {std::istreambuf_iterator<char>(file), {}};
    }
    // Runs `work` in a process of its own that may end at any point; whether it finished.
    static bool in_child(const std::function<void()> &work, int stop_at = 0)
    {
        const pid_t child = fork();
        if (child == 0)
        {
            steps = 0;
            crash_at = stop_at;
            work();
            _exit(0);
        }
        int status = 0;
        EXPECT_EQ(waitpid(child, &status, 0), child);
        EXPECT_TRUE(WIFEXITED(status) && (WEXITSTATUS(status) == 0 || WEXITSTATUS(status) == 9));
        return WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }
    // A process killed inside a write: half the pages are new and the journal undoes them.
    void leave_hot_journal(const std::string &file)
    {
        in_child(
            [&]
            {
                sqlite3 *db = nullptr;
                sqlite3_open(file.c_str(), &db);
                sqlite3_exec(db, "PRAGMA cache_size=2;BEGIN;UPDATE channels SET name='torn '||name",
                             nullptr, nullptr, nullptr);
                sqlite3_db_cacheflush(db);
                _exit(0);
            });
        ASSERT_TRUE(std::filesystem::exists(file + "-journal"));
        sqlite3 *db = nullptr;
        ASSERT_EQ(sqlite3_open_v2(file.c_str(), &db, SQLITE_OPEN_READONLY, nullptr), SQLITE_OK);
        ASSERT_NE(sqlite3_exec(db, "SELECT count(*) FROM channels", nullptr, nullptr, nullptr),
                  SQLITE_OK); // hot: a read-only open cannot undo it
        sqlite3_close(db);
    }
    // The list is wholly the old or the new one, and stays so through a details save.
    void expect_whole(const iptv::Catalog &old, const iptv::Catalog &replacement,
                      std::uint64_t *source = nullptr)
    {
        iptv::Catalog loaded;
        ASSERT_EQ(iptv::LoadCatalog(path, &loaded), iptv::StoreStatus::ok);
        const auto &want = loaded.source_id == old.source_id ? old : replacement;
        if (source)
            *source = loaded.source_id;
        ptv::VodDetails fetched;
        fetched.plot = "Fetched";
        fetched.complete = true;
        ASSERT_TRUE(ptv::save_vod_metadata(path, {{id(5), fetched}}, 5));
        auto metadata = details(want);
        metadata[id(5)] = fetched;
        expect_saved(want, metadata);
    }
    void clear()
    {
        for (const char *suffix : {"", "-journal", ".bak", ".bak-journal", ".new"})
            std::filesystem::remove(path + suffix);
    }
    std::string dir, path;
};
// A crash between a swap's two renames leaves the backup alone: every reader finds it.
TEST_F(VodSaveTest, CountsAreReadFromABackupLeftAlone)
{
    iptv::Catalog list;
    list.source_id = 7;
    for (unsigned i = 0; i < 500; ++i)
    {
        iptv::Channel item;
        item.source_id = 7;
        item.id = "id" + std::to_string(i);
        item.name = "Title";
        item.url = "https://stream.invalid/";
        ASSERT_TRUE(list.Add(item));
    }
    const auto file = dir + "/backup.sqlite3";
    for (const bool summary : {true, false})
    {
        ASSERT_TRUE(ptv::save_vod_list(file, list, {}, ptv::vod_summary(list, 5)));
        std::filesystem::rename(file, file + ".bak");
        if (summary)
        {
            const auto counts = ptv::load_vod_summary(file);
            EXPECT_TRUE(counts.valid);
            EXPECT_EQ(counts.titles, 500u);
        }
        else
        {
            iptv::StoreReport report;
            std::uint64_t source = 0;
            EXPECT_EQ(iptv::InspectCatalog(file, &report, &source), iptv::StoreStatus::ok);
            EXPECT_EQ(report.records, 500u);
            EXPECT_EQ(source, 7u);
        }
        EXPECT_TRUE(std::filesystem::exists(file));
        EXPECT_FALSE(std::filesystem::exists(file + ".bak"));
    }
    // Cancelled, it settles nothing.
    std::filesystem::rename(file, file + ".bak");
    const iptv::StoreControl control{[](void *) { return true; }, nullptr};
    EXPECT_FALSE(ptv::load_vod_summary(file, &control).valid);
    EXPECT_TRUE(std::filesystem::exists(file + ".bak"));
    EXPECT_FALSE(std::filesystem::exists(file));
}

// With their places known, pending details are found without going through the list.
TEST_F(VodSaveTest, PendingDetailsAreWrittenWhereTheirPlaceSays)
{
    iptv::Catalog list;
    list.source_id = 7;
    for (unsigned i = 0; i < 20000; ++i)
    {
        iptv::Channel item;
        item.source_id = 7;
        item.id = "id" + std::to_string(i);
        item.name = "Title";
        item.url = "https://stream.invalid/";
        ASSERT_TRUE(list.Add(item));
    }
    const auto file = dir + "/places.sqlite3";
    const auto asked = [&](std::uint32_t wrong_by, bool placed)
    {
        EXPECT_TRUE(ptv::save_vod_list(file, list, {}, ptv::vod_summary(list, 5)));
        ptv::VodMetadata pending;
        for (unsigned i = 19990; i < 20000; ++i)
        {
            auto &detail = pending["id" + std::to_string(i)];
            detail.plot = "Pending";
            detail.complete = true;
            if (placed)
                detail.place = i - wrong_by;
        }
        long calls = 0;
        const iptv::StoreControl control{[](void *count)
                                         {
                                             ++*static_cast<long *>(count);
                                             return false;
                                         },
                                         &calls};
        EXPECT_TRUE(ptv::save_vod_metadata(file, pending, iptv::Catalog::npos, &control));
        const auto saved = ptv::load_vod_metadata(file, list);
        for (const auto &[id, detail] : pending)
            EXPECT_EQ(saved.at(id).plot, "Pending") << id;
        return calls;
    };
    EXPECT_LT(asked(0, true), 50);
    EXPECT_GT(asked(0, false), 500);
    EXPECT_GT(asked(3, true), 500); // checked against the title, then looked for
}
} // namespace

TEST_F(VodSaveTest, ListDetailsAndSummaryReadBackAsSaved)
{
    const auto catalog = list(80);
    const auto metadata = details(catalog);
    ASSERT_TRUE(ptv::save_vod_list(path, catalog, metadata));
    expect_saved(catalog, metadata);
    // A title with its list picture alone takes no row, and older versions still know the file.
    EXPECT_LT(number("SELECT count(*) FROM vod_title_details"), 70);
    EXPECT_EQ(number("SELECT count(*) FROM vod_title_details WHERE position=0"), 0);
    EXPECT_EQ(number("PRAGMA user_version"), 7);
    const auto shorter = list(9, 8);
    ASSERT_TRUE(ptv::save_vod_list(path, shorter, {}));
    EXPECT_EQ(ptv::load_vod_summary(path).titles, 9u);
    ASSERT_TRUE(ptv::save_vod_list(path, iptv::Catalog{}, {}));
    EXPECT_TRUE(ptv::load_vod_summary(path).valid);
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(dir), {}), 1);
}
TEST_F(VodSaveTest, LargeListIsWrittenOnceAndSyncedOnce)
{
    const auto catalog = list(30000);
    const auto metadata = details(catalog);
    io_vfs::Scope io;
    ASSERT_TRUE(ptv::save_vod_list(path, catalog, metadata));
    const auto size = std::filesystem::file_size(path);
    ASSERT_GT(size, 3u * 1024u * 1024u); // more than SQLite's page cache
    EXPECT_LT(io_vfs::counts.written, size + size / 10);
    EXPECT_EQ(io_vfs::counts.syncs, 1u);
}
TEST_F(VodSaveTest, FailureAnywhereKeepsTheOldFile)
{
    const auto old = list(12);
    ASSERT_TRUE(ptv::save_vod_list(path, old, details(old)));
    const auto before = bytes();
    const auto small = list(40, 9);
    bool saved = false;
    for (std::uint64_t at = 1; !saved && at < 200; ++at)
    {
        io_vfs::Scope io;
        io_vfs::fail_from = at;
        saved = ptv::save_vod_list(path, small, details(small));
        if (!saved)
        {
            ASSERT_EQ(bytes(), before) << at;
            ASSERT_FALSE(std::filesystem::exists(path + ".new"));
        }
        else
            EXPECT_GT(at, 5u);
    }
    ASSERT_TRUE(saved);
    expect_saved(small, details(small));
}
TEST_F(VodSaveTest, FailureWhileWritingDetailsKeepsTheOldFile)
{
    const auto old = list(12);
    ASSERT_TRUE(ptv::save_vod_list(path, old, details(old)));
    const auto before = bytes();
    // Details larger than the page cache go to the file before the commit.
    const auto catalog = list(3000);
    ptv::VodMetadata metadata;
    for (unsigned i = 0; i < catalog.size(); ++i)
        metadata[id(i)].plot = std::string(4000, 'p');
    std::uint64_t total = 0;
    {
        io_vfs::Scope io;
        ASSERT_TRUE(ptv::save_vod_list(dir + "/other.sqlite3", catalog, metadata));
        total = io_vfs::counts.writes;
    }
    {
        io_vfs::Scope io;
        io_vfs::fail_from = total / 2;
        EXPECT_FALSE(ptv::save_vod_list(path, catalog, metadata));
    }
    EXPECT_EQ(bytes(), before);
    // The writer of the details refusing drops the rows already written too.
    EXPECT_NE(iptv::SaveCatalog(path, catalog, {}, nullptr,
                                {[](sqlite3 *, void *) { return false; }, nullptr}),
              iptv::StoreStatus::ok);
    EXPECT_EQ(bytes(), before);
    expect_saved(old, details(old));
}
TEST_F(VodSaveTest, OldFormatStillReadsAndTakesOneTitle)
{
    const auto catalog = list(6);
    save_old_format(catalog);
    auto read = ptv::load_vod_metadata(path, catalog);
    ASSERT_EQ(read.size(), 2u);
    EXPECT_EQ(read.at(id(1)).plot, "Old plot");
    EXPECT_TRUE(read.at(id(1)).complete);
    EXPECT_EQ(read.at(id(0)).poster, "https://image.invalid/0.jpg");
    ptv::VodDetails fetched;
    fetched.plot = "Fetched";
    fetched.complete = true;
    ASSERT_TRUE(ptv::save_vod_metadata(path, {{id(0), fetched}}, 0));
    read = ptv::load_vod_metadata(path, catalog);
    ASSERT_EQ(read.size(), 2u);
    EXPECT_EQ(read.at(id(0)).plot, "Fetched");
    EXPECT_EQ(read.at(id(1)).plot, "Old plot");
    // The next list save brings the file to the new format.
    ASSERT_TRUE(ptv::save_vod_list(path, catalog, read));
    expect_saved(catalog, read);
    EXPECT_EQ(number("SELECT count(*) FROM sqlite_master WHERE name='vod_details'"), 0);
}
TEST_F(VodSaveTest, OneTitleIsSavedByItselfWhereverTheListHoldsIt)
{
    const auto catalog = list(3000);
    auto metadata = details(catalog);
    ASSERT_TRUE(ptv::save_vod_list(path, catalog, metadata));
    ptv::VodDetails fetched{"Fetched plot", "Cast", "Drama", "1999", "9", "", true};
    {
        io_vfs::Scope io;
        ASSERT_TRUE(ptv::save_vod_metadata(path, {{id(1500), fetched}}, 1500));
        EXPECT_LT(io_vfs::counts.written, 1024u * 1024u);
    }
    metadata[id(1500)] = fetched;
    ASSERT_TRUE(ptv::save_vod_metadata(path, {{id(8), fetched}}, 4)); // the list has moved on
    metadata[id(8)] = fetched;
    ASSERT_TRUE(ptv::save_vod_metadata(path, {{id(10), fetched}}, iptv::Catalog::npos));
    metadata[id(10)] = fetched;
    ASSERT_TRUE(ptv::save_vod_metadata(path, {{"gone", fetched}}, 3));
    expect_saved(catalog, metadata);
    EXPECT_FALSE(ptv::save_vod_metadata(dir + "/missing.sqlite3", {{id(8), fetched}}));
}
TEST_F(VodSaveTest, JournalLeftByACrashDoesNotReachTheNewFile)
{
    const auto old = list(12);
    ASSERT_TRUE(ptv::save_vod_list(path, old, details(old)));
    std::ofstream(path + "-journal") << "left by a crash";
    const auto catalog = list(20);
    ASSERT_TRUE(ptv::save_vod_list(path, catalog, details(catalog)));
    EXPECT_FALSE(std::filesystem::exists(path + "-journal"));
    expect_saved(catalog, details(catalog));
}
TEST_F(VodSaveTest, CrashBetweenAnyTwoStepsOfASwapLeavesAWholeList)
{
    const auto old = list(600), replacement = list(500, 8);
    for (const bool hot : {false, true})
    {
        bool finished = false, saw_old = false, saw_new = false;
        for (int stop = 1; !finished && stop < 30; ++stop)
        {
            SCOPED_TRACE(stop);
            clear();
            ASSERT_TRUE(ptv::save_vod_list(path, old, details(old)));
            if (hot)
                leave_hot_journal(path);
            const auto save = [&] { ptv::save_vod_list(path, replacement, details(replacement)); };
            finished = in_child(save, stop);
            std::filesystem::create_directory(dir + "/state");
            for (const char *suffix : {"", "-journal", ".bak", ".bak-journal"})
                if (std::filesystem::exists(path + suffix))
                    std::filesystem::copy_file(path + suffix, dir + "/state/list" + suffix);
            std::uint64_t source = 0;
            expect_whole(old, replacement, &source);
            (source == old.source_id ? saw_old : saw_new) = true;
            // The same state met by a save, and by a load that crashes in turn.
            const auto restore = [&]
            {
                clear();
                for (const char *suffix : {"", "-journal", ".bak", ".bak-journal"})
                    if (std::filesystem::exists(dir + "/state/list" + suffix))
                        std::filesystem::copy_file(dir + "/state/list" + suffix, path + suffix);
            };
            restore();
            save();
            expect_whole(replacement, replacement);
            bool loaded = false;
            for (int again = 1; !loaded && again < 10; ++again)
            {
                restore();
                loaded = in_child(
                    [&]
                    {
                        iptv::Catalog catalog;
                        iptv::LoadCatalog(path, &catalog);
                    },
                    again);
                expect_whole(old, replacement);
            }
            EXPECT_TRUE(loaded);
            std::filesystem::remove_all(dir + "/state");
            if (HasFatalFailure())
                return;
        }
        EXPECT_TRUE(finished && saw_old && saw_new);
    }
}
TEST_F(VodSaveTest, FailedRenamePutsTheOldFileAndItsJournalBack)
{
    const auto old = list(600), replacement = list(500, 8);
    for (const char *suffix : {"", ".new", "-journal"})
    {
        SCOPED_TRACE(suffix);
        clear();
        ASSERT_TRUE(ptv::save_vod_list(path, old, details(old)));
        leave_hot_journal(path);
        const auto from = path + suffix;
        fail_rename_from = from.c_str();
        const bool saved = ptv::save_vod_list(path, replacement, details(replacement));
        fail_rename_from = nullptr;
        EXPECT_FALSE(saved);
        EXPECT_TRUE(std::filesystem::exists(path + "-journal"));
        for (const char *left : {".bak", ".bak-journal", ".new"})
            EXPECT_FALSE(std::filesystem::exists(path + left)) << left;
        std::uint64_t source = 0;
        expect_whole(old, replacement, &source);
        EXPECT_EQ(source, old.source_id);
    }
}
TEST_F(VodSaveTest, EveryReaderRecoversAWriteACrashCutShort)
{
    const auto catalog = list(600);
    ASSERT_TRUE(ptv::save_vod_list(path, catalog, details(catalog)));
    leave_hot_journal(path);
    EXPECT_EQ(ptv::load_vod_summary(path).titles, 600u);
    leave_hot_journal(path);
    iptv::StoreReport report;
    ASSERT_EQ(iptv::InspectCatalog(path, &report), iptv::StoreStatus::ok);
    EXPECT_EQ(report.records, 600u);
    leave_hot_journal(path);
    expect_saved(catalog, details(catalog));
}
// The drive refused the rollback: that is no damage.
TEST_F(VodSaveTest, AFailedRecoveryIsNotADamagedFile)
{
    const auto catalog = list(600);
    ASSERT_TRUE(ptv::save_vod_list(path, catalog, {}));
    leave_hot_journal(path);
    iptv::Catalog loaded;
    {
        io_vfs::Scope io;
        io_vfs::fail_from = 1;
        EXPECT_EQ(iptv::LoadCatalog(path, &loaded), iptv::StoreStatus::io_error);
    }
    EXPECT_EQ(iptv::LoadCatalog(path, &loaded), iptv::StoreStatus::ok);
}
TEST_F(VodSaveTest, RecoveryLeavesALiveWriterAlone)
{
    const auto catalog = list(600);
    ASSERT_TRUE(ptv::save_vod_list(path, catalog, {}));
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open(path.c_str(), &db), SQLITE_OK);
    ASSERT_EQ(
        sqlite3_exec(db, "BEGIN;UPDATE channels SET name='Renamed'", nullptr, nullptr, nullptr),
        SQLITE_OK);
    ASSERT_TRUE(std::filesystem::exists(path + "-journal"));
    iptv::Catalog loaded;
    ASSERT_EQ(iptv::LoadCatalog(path, &loaded), iptv::StoreStatus::ok); // the list as it was
    EXPECT_EQ(loaded[0].name, catalog[0].name);
    ASSERT_EQ(sqlite3_db_cacheflush(db), SQLITE_OK); // now the writer shuts readers out
    iptv::RecoverCatalog(path);
    EXPECT_TRUE(std::filesystem::exists(path + "-journal"));
    EXPECT_EQ(sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr), SQLITE_OK);
    sqlite3_close(db);
    ASSERT_EQ(iptv::LoadCatalog(path, &loaded), iptv::StoreStatus::ok);
    EXPECT_EQ(loaded[599].name, "Renamed");
}
TEST_F(VodSaveTest, DetailsSaveWaitsForAReader)
{
    const auto catalog = list(600);
    ASSERT_TRUE(ptv::save_vod_list(path, catalog, {}));
    sqlite3 *db = nullptr;
    sqlite3_stmt *stmt = nullptr;
    ASSERT_EQ(sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr), SQLITE_OK);
    ASSERT_EQ(
        sqlite3_prepare_v2(db, "SELECT name FROM channels ORDER BY position", -1, &stmt, nullptr),
        SQLITE_OK);
    ASSERT_EQ(sqlite3_step(stmt), SQLITE_ROW);
    ptv::VodDetails fetched;
    fetched.plot = "Fetched";
    bool saved = false;
    std::thread writer([&] { saved = ptv::save_vod_metadata(path, {{id(1), fetched}}, 1); });
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    int rows = 1;
    while (sqlite3_step(stmt) == SQLITE_ROW)
        ++rows;
    sqlite3_finalize(stmt);
    writer.join();
    EXPECT_EQ(rows, 600);
    EXPECT_TRUE(saved);
    EXPECT_EQ(ptv::load_vod_metadata(path, catalog).at(id(1)).plot, "Fetched");
    sqlite3_close(db);
}
TEST_F(VodSaveTest, FileWithBothTablesUsesTheOneInListOrder)
{
    const auto catalog = list(6);
    save_old_format(catalog);
    sql("CREATE TABLE vod_title_details(position INTEGER PRIMARY KEY,id TEXT,plot TEXT,"
        "cast_names TEXT,genre TEXT,year TEXT,rating TEXT,poster TEXT,complete INTEGER);"
        "INSERT INTO vod_title_details VALUES(1,'title-1','New plot','','','','',NULL,1)");
    ptv::VodDetails fetched;
    fetched.plot = "Fetched";
    ASSERT_TRUE(ptv::save_vod_metadata(path, {{id(2), fetched}}, 2));
    const auto read = ptv::load_vod_metadata(path, catalog);
    EXPECT_EQ(read.at(id(1)).plot, "New plot");
    EXPECT_EQ(read.at(id(2)).plot, "Fetched");
    EXPECT_EQ(number("SELECT count(*) FROM vod_details"), 2);
}
TEST_F(VodSaveTest, DetailsSaveReportsSqliteErrorsAndNeverHidesTheOldTable)
{
    const auto catalog = list(6);
    save_old_format(catalog);
    const ptv::VodDetails fetched;
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open(path.c_str(), &db), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(db, "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr), SQLITE_OK);
    EXPECT_FALSE(ptv::save_vod_metadata(path, {{id(2), fetched}}, 2));
    sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr);
    sqlite3_close(db);
    EXPECT_EQ(number("SELECT count(*) FROM sqlite_master WHERE name='vod_title_details'"), 0);
    EXPECT_EQ(ptv::load_vod_metadata(path, catalog).at(id(1)).plot, "Old plot");
    // A title the list lacks is no error; a list that cannot be looked in is.
    EXPECT_TRUE(ptv::save_vod_metadata(path, {{"gone", fetched}}));
    sql("DROP TABLE channels");
    EXPECT_FALSE(ptv::save_vod_metadata(path, {{id(2), fetched}}, 2));
}
