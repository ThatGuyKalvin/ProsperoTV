// ProsperoTV - The source store: saves in small steps, pages, searches, and what a cut leaves.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "host_platform.hpp"
#include "io_vfs.hpp"
#include "tv/diag.hpp"
#include "tv/source_store.hpp"
#include "tv/title_keys.hpp"
#include "ui_thread_check.hpp"
#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#if defined(__SANITIZE_ADDRESS__)
#include <sanitizer/allocator_interface.h>
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#include <sanitizer/allocator_interface.h>
#define __SANITIZE_ADDRESS__ 1
#endif
#endif

// Before every rename and delete of a file, SQLite's too.
std::function<void()> g_file_step;
std::function<void(const std::string &from, const std::string &to)> g_file_change; // to: or none
// What to say of a file's stat(), and of a folder's sync; 0: what is so.
std::function<int(const std::string &)> g_stat;
std::function<int()> g_folder_sync;
extern "C" int renameat(int from_folder, const char *from, int to_folder, const char *to) noexcept
{
    if (g_file_step)
        g_file_step();
    if (g_file_change)
        g_file_change(from, to);
    return static_cast<int>(syscall(SYS_renameat2, from_folder, from, to_folder, to, 0));
}
extern "C" int unlinkat(int folder, const char *path, int flags) noexcept
{
    if (g_file_step)
        g_file_step();
    if (g_file_change)
        g_file_change(path, "");
    return static_cast<int>(syscall(SYS_unlinkat, folder, path, flags));
}
extern "C" int unlink(const char *path) noexcept
{
    return unlinkat(AT_FDCWD, path, 0);
}
extern "C" int stat(const char *path, struct stat *file) noexcept
{
    if (const int error = g_stat ? g_stat(path) : 0)
    {
        errno = error;
        return -1;
    }
    return static_cast<int>(syscall(SYS_newfstatat, AT_FDCWD, path, file, 0));
}
static int sync_now(long call, int file)
{
    struct stat what = {};
    if (g_folder_sync && fstat(file, &what) == 0 && S_ISDIR(what.st_mode))
        if (const int error = g_folder_sync())
        {
            errno = error;
            return -1;
        }
    return static_cast<int>(syscall(call, file));
}
extern "C" int fsync(int file)
{
    return sync_now(SYS_fsync, file);
}
extern "C" int fdatasync(int file)
{
    return sync_now(SYS_fdatasync, file);
}

namespace
{
using namespace ptv::store;
using ptv::SourceStore;
using Step = SourceStore::Writer::Step;
namespace fs = std::filesystem;

constexpr std::uint64_t kSource = 0xfedcba9876543210ull; // its top bit set: SQLite's are signed
constexpr const char *kJob = "ptv-vod";                  // JobClass::flush at its checkpoints

bool soon(const std::function<bool()> &done,
          std::chrono::milliseconds within = std::chrono::seconds(20))
{
    const auto until = std::chrono::steady_clock::now() + within;
    while (!done())
    {
        if (std::chrono::steady_clock::now() > until)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

struct Job : ptv::jobs::Job
{
    explicit Job(std::function<void(Job &)> body = {})
        : ptv::jobs::Job(ptv::jobs::JobClass::flush), body(std::move(body))
    {
    }
    std::function<void(Job &)> body;
    void run() override
    {
        body(*this);
    }
};
// Runs on a thread of its own, as every use of the store must.
void work(const std::function<void(Job &)> &body)
{
    std::thread(
        [&]
        {
            Job job;
            body(job);
        })
        .join();
}
// The same for what might never end: it is let go after some seconds, and the test fails.
void bounded(const std::function<void(Job &)> &body)
{
    ptv::jobs::Scheduler jobs(nullptr);
    const auto job = std::make_shared<Job>([&](Job &self) { body(self); });
    jobs.run_now(job);
    if (!soon([&] { return job->ended(); }, std::chrono::seconds(10)))
    {
        ADD_FAILURE() << "it never ends";
        jobs.cancel(job);
    }
    const ptv::jobs::AllowBlocking end("test");
    jobs.shutdown();
}
// The same as work(), going on beside the test; whatever holds it is let go first.
struct Beside
{
    std::thread thread;
    std::atomic<bool> done{false};
    explicit Beside(std::function<void(Job &)> body)
        : thread(
              [this, body = std::move(body)]
              {
                  Job job;
                  body(job);
                  done = true;
              })
    {
    }
    ~Beside()
    {
        host::release_workers();
        thread.join();
    }
};

// ---- what the connections run ----
struct Trace
{
    std::mutex mutex;
    std::vector<std::string> statements; // with their values
    std::set<std::string> texts;         // without
    struct Count
    {
        long long rows = 0, keys = 0; // list rows, and index rows and words, in a transaction
        bool open = false;
    };
    std::map<sqlite3 *, Count> counts;
    std::vector<long long> transactions;
    long long most_keys = 0;
} g_trace;
bool writes(std::string_view sql, std::initializer_list<const char *> tables)
{
    for (const std::string table : tables)
        if (sql.starts_with("INSERT INTO " + table + " ") ||
            sql.starts_with("DELETE FROM " + table + " "))
            return true;
    return false;
}
int trace(unsigned event, void *, void *statement_, void *)
{
    auto *statement = static_cast<sqlite3_stmt *>(statement_);
    auto *db = sqlite3_db_handle(statement);
    const std::string_view sql = sqlite3_sql(statement);
    const std::lock_guard lock(g_trace.mutex);
    auto &[rows, keys, open] = g_trace.counts[db];
    if (event == SQLITE_TRACE_PROFILE) // it has ended: its changes are counted
    {
        const bool list = writes(sql, {"title", "channel"});
        if (list || writes(sql, {"entry", "word"}))
        {
            EXPECT_TRUE(open) << sql;
            (list ? rows : keys) += sqlite3_changes(db);
        }
        return 0;
    }
    if (sql.starts_with("BEGIN"))
    {
        rows = keys = 0;
        open = true;
    }
    else if (sql.starts_with("COMMIT") || sql.starts_with("ROLLBACK"))
    {
        g_trace.transactions.push_back(rows);
        g_trace.most_keys = std::max(g_trace.most_keys, keys);
        open = false;
    }
    g_trace.texts.emplace(sql);
    if (g_trace.statements.size() < 100000)
    {
        char *text = sqlite3_expanded_sql(statement);
        g_trace.statements.emplace_back(text ? text : "");
        sqlite3_free(text);
    }
    return 0;
}
int trace_connection(sqlite3 *db, char **, const sqlite3_api_routines *)
{
    return sqlite3_trace_v2(db, SQLITE_TRACE_STMT | SQLITE_TRACE_PROFILE, trace, nullptr);
}
// Every connection opened while it lives is traced.
class Traced
{
  public:
    Traced()
    {
        clear();
        sqlite3_auto_extension(reinterpret_cast<void (*)()>(trace_connection));
    }
    ~Traced()
    {
        sqlite3_cancel_auto_extension(reinterpret_cast<void (*)()>(trace_connection));
    }
    Traced(const Traced &) = delete;
    Traced &operator=(const Traced &) = delete;
    static void clear()
    {
        const std::lock_guard lock(g_trace.mutex);
        g_trace.statements.clear();
        g_trace.texts.clear();
        g_trace.counts.clear();
        g_trace.transactions.clear();
        g_trace.most_keys = 0;
    }
    static unsigned running(std::string_view part)
    {
        const std::lock_guard lock(g_trace.mutex);
        return static_cast<unsigned>(
            std::count_if(g_trace.statements.begin(), g_trace.statements.end(),
                          [&](const auto &sql) { return sql.find(part) != std::string::npos; }));
    }
};

// ---- rows ----
struct Title
{
    std::string id, fold;
    std::vector<std::string> words;
    std::int64_t cat = 0, added = 0;
    std::optional<std::int64_t> tmdb = {};
};
std::vector<std::string> split(const std::string &fold)
{
    std::vector<std::string> words;
    std::string word;
    for (const char c : fold + " ")
        if (c != ' ')
            word += c;
        else if (!word.empty())
            words.push_back(std::exchange(word, {}));
    return words;
}
Title title(std::string id, std::string fold, std::int64_t cat = 0, std::int64_t added = 0)
{
    auto words = split(fold);
    return {std::move(id), std::move(fold), std::move(words), cat, added};
}
std::vector<Title> numbered(const std::string &tag, unsigned count)
{
    std::vector<Title> rows;
    for (unsigned i = 0; i < count; ++i)
    {
        const auto number = std::to_string(100000 + i * 7919 % 99991);
        rows.push_back(title(tag + number, "item" + number + " " + tag));
    }
    return rows;
}
bool stage(SourceStore::Writer &writer, const std::vector<Title> &rows)
{
    std::vector<TitleIn> in;
    for (const auto &row : rows)
    {
        auto &to = in.emplace_back();
        to.id = row.id;
        to.name = row.fold;
        to.tmdb = row.tmdb;
        to.cat = row.cat;
        to.added = row.added;
    }
    return writer.stage(std::span<const TitleIn>(in));
}
bool stage_channels(SourceStore::Writer &writer, const std::vector<Title> &rows)
{
    std::vector<ChannelIn> in;
    for (const auto &row : rows)
    {
        auto &to = in.emplace_back();
        to.id = row.id;
        to.name = row.fold;
        to.cat = row.cat;
    }
    return writer.stage(std::span<const ChannelIn>(in));
}
bool order(SourceStore::Writer &writer)
{
    for (;;)
        if (const auto step = writer.order_chunk(); step != Step::more)
            return step == Step::done;
}
bool save(SourceStore &store, Job &job, Kind kind, const std::vector<Title> &rows,
          std::uint64_t saved = 1000)
{
    const auto writer = store.write(kind, saved, job);
    return writer && (kind == Kind::live ? stage_channels(*writer, rows) : stage(*writer, rows)) &&
           order(*writer) && writer->flip();
}
std::vector<std::string> sorted_ids(std::vector<Title> rows)
{
    std::sort(rows.begin(), rows.end(), [](const Title &a, const Title &b)
              { return std::tie(a.fold, a.id) < std::tie(b.fold, b.id); });
    std::vector<std::string> ids;
    for (auto &row : rows)
        ids.push_back(std::move(row.id));
    return ids;
}
template <class Pages> std::vector<std::string> all_ids(const Pages &read, Key after = {})
{
    std::vector<std::string> ids;
    for (int pages = 0; pages < 100000; ++pages)
    {
        const auto page = read(after);
        EXPECT_EQ(page.state, Read::ok);
        for (const auto &row : page.rows)
            ids.push_back(row.id);
        if (page.state != Read::ok || !page.more)
            return ids;
        const auto before = std::exchange(after, page.next);
        if (std::tie(after.fold, after.id, after.added, after.pos) ==
            std::tie(before.fold, before.id, before.added, before.pos))
            break;
    }
    ADD_FAILURE() << "the pages never end";
    return ids;
}
std::vector<std::string> all_titles(const SourceStore &store, Job &job, TitleQuery query = {},
                                    unsigned limit = 50)
{
    return all_ids([&](const Key &after) { return store.titles(job, query, after, limit); });
}
std::vector<std::string> found(const SourceStore &store, Job &job, const std::string &text,
                               KindMask kinds = kAllKinds, unsigned limit = 50)
{
    return all_ids([&](const Key &after) { return store.search(job, text, kinds, after, limit); });
}

class SourceStoreTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        host::reset();
        char pattern[] = "/tmp/prosperotv-source-store-XXXXXX";
        dir = mkdtemp(pattern);
        path = dir + "/list.sqlite3.lists.sqlite3";
    }
    void TearDown() override
    {
        host::reset();
        fs::remove_all(dir);
    }
    // The file and its journal as they lie there now: what a killed app would leave.
    std::string crash_copy()
    {
        const auto copy = dir + "/crash" + std::to_string(++copies) + ".sqlite3";
        fs::copy_file(path, copy);
        if (fs::exists(path + "-journal"))
            fs::copy_file(path + "-journal", copy + "-journal");
        return copy;
    }
    std::string files_bytes() const
    {
        std::ifstream file(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), {});
    }
    static std::unique_ptr<SourceStore> open(const std::string &file, Role role, Job &job,
                                             std::uint64_t source = kSource)
    {
        return SourceStore::open(file, source, role, job);
    }
    static Opened opening(const std::string &file, Role role, Job &job,
                          std::uint64_t source = kSource)
    {
        auto result = Opened::failed;
        const auto store = SourceStore::open(file, source, role, job, &result);
        EXPECT_EQ(store != nullptr, result == Opened::ok);
        return result;
    }
    static std::int64_t clean(const std::string &file)
    {
        return number(file, "SELECT value FROM meta WHERE key='clean'");
    }
    std::set<std::string> files() const
    {
        std::set<std::string> names;
        for (const auto &entry : fs::directory_iterator(dir))
            names.insert(entry.path().filename());
        return names;
    }
    static std::int64_t number(const std::string &file, const char *sql)
    {
        sqlite3 *db = nullptr;
        sqlite3_stmt *statement = nullptr;
        std::int64_t value = -1;
        if (sqlite3_open_v2(file.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK &&
            sqlite3_prepare_v2(db, sql, -1, &statement, nullptr) == SQLITE_OK &&
            sqlite3_step(statement) == SQLITE_ROW)
            value = sqlite3_column_int64(statement, 0);
        else
            ADD_FAILURE() << sql << ": " << sqlite3_errmsg(db);
        sqlite3_finalize(statement);
        sqlite3_close(db);
        return value;
    }
    static void change(const std::string &file, const std::string &sql)
    {
        sqlite3 *db = nullptr;
        ASSERT_EQ(sqlite3_open_v2(file.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr), SQLITE_OK);
        EXPECT_EQ(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr), SQLITE_OK);
        sqlite3_close(db);
    }
    void first_list(const std::vector<Title> &rows, Kind kind = Kind::movies)
    {
        work(
            [&](Job &job)
            {
                const auto store = open(path, Role::writer, job);
                ASSERT_TRUE(store);
                ASSERT_TRUE(save(*store, job, kind, rows));
            });
    }
    // The films a reader finds in `file`.
    std::vector<std::string> films(const std::string &file)
    {
        std::vector<std::string> ids;
        work(
            [&](Job &job)
            {
                const auto store = open(file, Role::reader, job);
                ASSERT_TRUE(store);
                ids = all_titles(*store, job);
            });
        return ids;
    }
    std::string dir, path;
    int copies = 0;
};

TEST_F(SourceStoreTest, AFlipIsAtomic)
{
    const auto old_rows = numbered("old", 120), new_rows = numbered("new", 150);
    first_list(old_rows);
    const auto flip = host::hold({kJob, "store/flip"});
    std::atomic<bool> saved{false};
    Beside writer(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            saved = store && save(*store, job, Kind::movies, new_rows, 2000);
        });
    ASSERT_TRUE(soon([&] { return host::held(flip); }));
    EXPECT_EQ(films(path), sorted_ids(old_rows)); // all of the new one is written by now
    const auto commit = host::hold({kJob, "store/commit"});
    host::release(flip);
    ASSERT_TRUE(soon([&] { return host::held(commit); }));
    const auto crashed = crash_copy();
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::reader, job);
            ASSERT_TRUE(store);
            EXPECT_EQ(store->titles(job, {}).state, Read::busy);
        });
    host::release(commit);
    ASSERT_TRUE(soon([&] { return writer.done.load(); }));
    EXPECT_TRUE(saved);
    EXPECT_EQ(films(path), sorted_ids(new_rows));
    EXPECT_EQ(films(crashed), sorted_ids(old_rows));
    work(
        [&](Job &job)
        {
            const auto info = open(path, Role::reader, job)->info(job, Kind::movies);
            EXPECT_EQ(info.gen, 2);
            EXPECT_EQ(info.saved, 2000u);
            EXPECT_EQ(info.rows, 150);
        });
}

// Killed, or let go, at each step: the old list is whole, and prune() leaves nothing of the new.
TEST_F(SourceStoreTest, ACutSaveNeverTouchesTheOldList)
{
    const auto old_rows = numbered("old", 2100), new_rows = numbered("new", 4500);
    first_list(old_rows);
    struct Cut
    {
        const char *point;
        unsigned skip;
    };
    for (const auto &[point, skip] :
         {Cut{"store/stage", 0}, Cut{"store/stage", 2}, Cut{"store/chunk", 0},
          Cut{"store/chunk", 1}, Cut{"store/chunk", 3}, Cut{"store/chunk", 4},
          Cut{"store/commit", 1}, Cut{"store/commit", 4}, Cut{"store/commit", 5},
          Cut{"store/flip", 0}})
    {
        SCOPED_TRACE(std::string(point) + " " + std::to_string(skip));
        ptv::jobs::Scheduler jobs(nullptr);
        host::Hold spec{kJob, point};
        spec.skip = skip;
        const auto hold = host::hold(spec);
        std::atomic<bool> saved{true};
        bool staged = false;
        auto fault = Fault::none;
        const auto job = std::make_shared<Job>(
            [&](Job &self)
            {
                const auto store = open(path, Role::writer, self);
                const auto writer = store ? store->write(Kind::movies, 2000, self) : nullptr;
                staged = writer && stage(*writer, new_rows);
                saved = staged && order(*writer) && writer->flip();
                fault = writer ? writer->fault() : Fault::none;
            });
        jobs.run_now(job);
        ASSERT_TRUE(soon([&] { return host::held(hold); }));
        const auto crashed = crash_copy();
        jobs.interrupt_one(job);
        host::release(hold);
        ASSERT_TRUE(soon([&] { return job->ended(); }));
        EXPECT_FALSE(saved);
        EXPECT_EQ(staged, std::string(point) != "store/stage"); // let go there, it says so there
        EXPECT_EQ(fault, Fault::cancelled);
        EXPECT_FALSE(fs::exists(path + ".sort"));
        for (const auto &file : {path, crashed})
        {
            EXPECT_EQ(films(file), sorted_ids(old_rows));
            EXPECT_EQ(number(file, "SELECT value FROM meta WHERE key='clean'"), 1);
            work([&](Job &pruning)
                 { EXPECT_TRUE(open(file, Role::writer, pruning)->prune(pruning)); });
            EXPECT_EQ(number(file, "SELECT count(*) FROM title"), 2100);
            EXPECT_EQ(number(file, "SELECT count(*) FROM entry"), 4 * 2100);
            EXPECT_EQ(number(file, "SELECT count(*) FROM word"), 2100 + 17); // 128 titles a row
            EXPECT_EQ(films(file), sorted_ids(old_rows));
        }
        const ptv::jobs::AllowBlocking end("test");
        jobs.shutdown();
    }
    first_list(new_rows); // over what the cuts left
    EXPECT_EQ(films(path), sorted_ids(new_rows));
}

// A whole save with every write failing from the nth on, for each n: what a crash there leaves.
TEST_F(SourceStoreTest, WhereverASaveBreaksOneWholeListIsThere)
{
    const auto old_rows = numbered("old", 60), new_rows = numbered("new", 70);
    const auto before = sorted_ids(old_rows), after = sorted_ids(new_rows);
    first_list(old_rows);
    fs::rename(path, dir + "/start");
    unsigned kept = 0, replaced = 0, journals = 0;
    bool whole = false;
    for (std::uint64_t at = 1; !whole && at < 2000; ++at)
    {
        fs::copy_file(dir + "/start", path, fs::copy_options::overwrite_existing);
        fs::remove(path + "-journal");
        bool flipped = false;
        work(
            [&](Job &job)
            {
                io_vfs::Scope io;
                io_vfs::fail_from = at;
                if (const auto store = open(path, Role::writer, job))
                {
                    flipped = save(*store, job, Kind::movies, new_rows);
                    whole = store->prune(job) && flipped;
                }
            });
        journals += fs::exists(path + "-journal");
        if (at % 2) // a reader is the first to find it, or a writer
            work([&](Job &job) { EXPECT_TRUE(open(path, Role::writer, job)); });
        const auto now = films(path);
        EXPECT_TRUE(now == before || now == after) << at << ": " << now.size();
        EXPECT_TRUE(!flipped || now == after) << at;
        ++(now == before ? kept : replaced);
    }
    EXPECT_TRUE(whole);
    EXPECT_GT(kept, 10u);
    EXPECT_GT(replaced, 2u); // prune broke
    EXPECT_GT(journals, 5u); // some left a journal to take back
}

TEST_F(SourceStoreTest, KeysetContinuesAcrossAFlip)
{
    std::vector<Title> old_rows, new_rows;
    for (int i = 0; i < 200; ++i)
    {
        const auto row = title("id" + std::to_string(i), "name" + std::to_string(1000 + i));
        if (i % 7)
            old_rows.push_back(row);
        if (i % 5) // the key's own title, id25, is gone from the new one
            new_rows.push_back(row);
    }
    first_list(old_rows);
    work(
        [&](Job &job)
        {
            const auto reader = open(path, Role::reader, job);
            Key after;
            for (int pages = 0; after.id != "id25"; ++pages)
            {
                const auto page = reader->titles(job, {}, after, 1);
                ASSERT_EQ(page.state, Read::ok);
                ASSERT_LT(pages, 200);
                after = page.next;
            }
            {
                const auto store = open(path, Role::writer, job);
                ASSERT_TRUE(save(*store, job, Kind::movies, new_rows));
                ASSERT_TRUE(store->prune(job));
            }
            std::vector<std::string> expected;
            for (const auto &row : new_rows)
                if (row.fold > after.fold)
                    expected.push_back(row.id);
            EXPECT_EQ(all_ids([&](const Key &at) { return reader->titles(job, {}, at, 9); }, after),
                      expected);
            EXPECT_EQ(all_ids([&](const Key &at)
                              { return reader->search(job, "name", kAllKinds, at, 9); }, after),
                      expected);
        });
}

TEST_F(SourceStoreTest, NoTransactionWritesMoreThan2000Rows)
{
    const Traced traced;
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            for (int round = 0; round < 2; ++round)
            {
                ASSERT_TRUE(save(*store, job, Kind::live, numbered("live", 4100)));
                ASSERT_TRUE(save(*store, job, Kind::movies, numbered("film", 6500)));
                ASSERT_TRUE(store->prune(job));
            }
        });
    EXPECT_EQ(number(path, "SELECT count(*) FROM title"), 6500);
    EXPECT_EQ(number(path, "SELECT count(*) FROM channel"), 4100);
    long long most = 0, all = 0;
    for (const auto rows : g_trace.transactions)
    {
        most = std::max(most, rows);
        all += rows;
    }
    EXPECT_EQ(most, 2000);
    // Written twice, and the first generation deleted: all were counted.
    EXPECT_EQ(all, 3 * (4100 + 6500));
}

// Every statement there is: none sorts, and none reads a whole table but the ones named.
TEST_F(SourceStoreTest, EveryStatementUsesItsIndex)
{
    first_list(numbered("film", 10));
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open(path.c_str(), &db), SQLITE_OK);
    for (const std::string sql : SourceStore::statements())
    {
        sqlite3_stmt *plan = nullptr;
        ASSERT_EQ(sqlite3_prepare_v2(db, ("EXPLAIN QUERY PLAN " + sql).c_str(), -1, &plan, nullptr),
                  SQLITE_OK)
            << sql << ": " << sqlite3_errmsg(db);
        while (sqlite3_step(plan) == SQLITE_ROW)
        {
            const std::string step = reinterpret_cast<const char *>(sqlite3_column_text(plan, 3));
            EXPECT_EQ(step.find("TEMP B-TREE"), std::string::npos) << sql << "\n" << step;
            // The first has a few rows in all, the other is no table.
            if (!sql.starts_with("SELECT 1 FROM list") && step != "SCAN CONSTANT ROW")
                EXPECT_EQ(step.find("SCAN"), std::string::npos) << sql << "\n" << step;
            for (const auto &[part, index] :
                 std::map<std::string, std::string>{{"(e.b,e.at)>=", "a=? AND (b,at)>("},
                                                    {"(e.a,e.b,e.at)>", "ix=? AND (a,b,at)>("},
                                                    {"(ix,a,b,at)<=", "(ix,a,b,at)<("},
                                                    {"(w,last)<=", "(w,last)<("}})
                if (sql.find(part) != std::string::npos && step.find(" t ") == std::string::npos)
                    EXPECT_NE(step.find(index), std::string::npos) << sql << "\n" << step;
        }
        sqlite3_finalize(plan);
    }
    sqlite3_close(db);
}

TEST_F(SourceStoreTest, SortedInsertUsesNoTempBtree)
{
    constexpr unsigned kFilms = 203000;
    const Traced traced;
    long long peak = 0;
    std::uint64_t written = 0;
    work(
        [&](Job &job)
        {
            const io_vfs::Scope io;
            const auto before = sqlite3_memory_used();
            sqlite3_memory_highwater(1);
            const auto store = open(path, Role::writer, job);
            const auto writer = store->write(Kind::movies, 1000, job);
            ASSERT_TRUE(writer);
            for (unsigned at = 0; at < kFilms; at += SourceStore::kBatchRows)
            {
                std::vector<Title> rows;
                for (unsigned i = at; i < std::min(at + SourceStore::kBatchRows, kFilms); ++i)
                {
                    const auto mixed = std::to_string(1000000000u + i * 2654435761u % 3000000000u);
                    rows.push_back(title("movie-" + std::to_string(i),
                                         "w" + mixed.substr(0, 3) + " x" + mixed.substr(3)));
                    rows.back().tmdb = i;
                }
                ASSERT_TRUE(stage(*writer, rows));
            }
            ASSERT_TRUE(order(*writer));
            ASSERT_TRUE(writer->flip());
            peak = sqlite3_memory_highwater(0) - before;
            written = io_vfs::counts.written;
        });
    EXPECT_GT(peak, 1024 * 1024);
    EXPECT_LE(peak, 8 * 1024 * 1024);
    EXPECT_LE(written, 3 * fs::file_size(path)); // sorted: no page is written again and again
    EXPECT_EQ(g_trace.most_keys, 20000);
    // What it ran is what EveryStatementUsesItsIndex looks at.
    std::set<std::string> known;
    for (const std::string sql : SourceStore::statements())
        known.insert(sql);
    for (const auto &sql : g_trace.texts)
        if (sql.find(" FROM ") != std::string::npos || sql.find(" INTO ") != std::string::npos)
            if (sql.find("sqlite_master") == std::string::npos &&
                sql.find(" block") == std::string::npos) // what it sorts in
                EXPECT_TRUE(known.count(sql)) << sql;
    EXPECT_EQ(number(path, "SELECT count(*) FROM title"), kFilms);
}

TEST_F(SourceStoreTest, ASecondWriterIsRefused)
{
    first_list(numbered("film", 10));
    work(
        [&](Job &job)
        {
            auto store = open(path, Role::writer, job);
            ASSERT_TRUE(store);
            EXPECT_EQ(opening(path, Role::writer, job), Opened::other_writer);
            // However its path is spelled.
            const auto name = "/" + fs::path(path).filename().string();
            for (const std::string between : {"/.", "/", "/none/..", "/./none//.././"})
                EXPECT_EQ(opening(dir + between + name, Role::writer, job), Opened::other_writer)
                    << between;
            EXPECT_FALSE(SourceStore::remove(path, job));
            EXPECT_TRUE(fs::exists(path));
            auto writer = store->write(Kind::movies, 1000, job);
            ASSERT_TRUE(writer);
            EXPECT_FALSE(store->write(Kind::series, 1000, job));
            EXPECT_FALSE(store->prune(job));
            const auto reader = open(path, Role::reader, job);
            ASSERT_TRUE(reader);
            EXPECT_FALSE(reader->write(Kind::movies, 1000, job));
            writer.reset();
            EXPECT_TRUE(store->write(Kind::series, 1000, job));
            store.reset();
            EXPECT_TRUE(open(path, Role::writer, job));
        });
}

TEST_F(SourceStoreTest, AReaderGetsBusyAndRetriesNeverBlocks)
{
    const auto old_rows = numbered("old", 80), new_rows = numbered("new", 90);
    first_list(old_rows);
    std::unique_ptr<SourceStore> reader;
    work(
        [&](Job &job)
        {
            reader = open(path, Role::reader, job);
            ASSERT_TRUE(reader);
            EXPECT_EQ(all_titles(*reader, job), sorted_ids(old_rows));
        });
    const auto hold = host::hold({kJob, "store/commit"});
    Beside writer(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            EXPECT_TRUE(store && save(*store, job, Kind::movies, new_rows));
        });
    ASSERT_TRUE(soon([&] { return host::held(hold); }));
    work(
        [&](Job &job)
        {
            // The quickest of some: a busy machine may stop this thread at any time.
            double quickest = 1e9;
            for (int i = 0; i < 20; ++i)
            {
                const auto started = std::chrono::steady_clock::now();
                const auto page = reader->titles(job, {});
                quickest = std::min(quickest, std::chrono::duration<double, std::milli>(
                                                  std::chrono::steady_clock::now() - started)
                                                  .count());
                EXPECT_EQ(page.state, Read::busy);
                EXPECT_TRUE(page.rows.empty());
            }
            EXPECT_LT(quickest, 1.0);
            EXPECT_EQ(reader->info(job, Kind::movies).state, Read::busy);
            EXPECT_EQ(reader->search(job, "old", kAllKinds).state, Read::busy);
        });
    host::release(hold);
    ASSERT_TRUE(soon([&] { return writer.done.load(); }));
    work([&](Job &job) { EXPECT_EQ(all_titles(*reader, job), sorted_ids(new_rows)); });
    reader.reset();
}

// The writer stops for a read it refused, before its next transaction, and for no other.
TEST_F(SourceStoreTest, TheWriterLetsARefusedReadIn)
{
    struct Sleeps final : host::Clock
    {
        std::atomic<unsigned> count{0};
        std::atomic<bool> read{false};
        void *thread_start(void *(*)(void *), void *, std::size_t) override
        {
            return nullptr;
        }
        int thread_join(void *) override
        {
            return -1;
        }
        int thread_detach(void *) override
        {
            return -1;
        }
        void sleep_ms(unsigned) override
        {
            ++count;
            EXPECT_TRUE(soon([&] { return read.load(); })); // the first sleep lasts until then
        }
        std::uint64_t unix_time() override
        {
            return 1000;
        }
        std::uint64_t monotonic_us() override
        {
            return 1000;
        }
    } sleeps;
    first_list(numbered("old", 50));
    host::set_clock(&sleeps);
    {
        const auto hold = host::hold({kJob, "store/commit"});
        Beside writer(
            [&](Job &job)
            {
                const auto store = open(path, Role::writer, job);
                EXPECT_TRUE(store && save(*store, job, Kind::movies, numbered("new", 4100)));
            });
        EXPECT_TRUE(soon([&] { return host::held(hold); }));
        work(
            [&](Job &job)
            {
                const auto reader = open(path, Role::reader, job);
                EXPECT_EQ(reader->titles(job, {}).state, Read::busy);
                EXPECT_EQ(sleeps.count, 0u);
                host::release(hold);
                EXPECT_TRUE(soon([&] { return sleeps.count == 1; }));
                EXPECT_EQ(reader->titles(job, {}).state, Read::ok);
                sleeps.read = true;
            });
        EXPECT_TRUE(soon([&] { return writer.done.load(); }));
    }
    host::set_clock(nullptr);
    EXPECT_EQ(sleeps.count, 1u);
}

// A read of several statements holds the writer off until it is done: one generation, whole.
TEST_F(SourceStoreTest, AReadSeesOneGeneration)
{
    std::vector<Title> old_rows, new_rows;
    for (int i = 0; i < 300; ++i)
    {
        old_rows.push_back(title("old" + std::to_string(i), "same" + std::to_string(i)));
        new_rows.push_back(title("new" + std::to_string(i), "same" + std::to_string(i)));
    }
    first_list(old_rows);
    const auto hold = host::hold({kJob, "store/read", 0, 2}); // its third batch
    Page<SearchRow> page;
    Beside reader(
        [&](Job &job)
        {
            const auto store = open(path, Role::reader, job);
            page = store->search(job, "same", mask(Kind::movies), {}, 300);
        });
    ASSERT_TRUE(soon([&] { return host::held(hold); }));
    std::atomic<bool> pruned{false};
    Beside writer(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            pruned = store && save(*store, job, Kind::movies, new_rows) && store->prune(job);
        });
    // It has come to its first commit, which waits for the reader.
    ASSERT_TRUE(soon(
        [&]
        {
            sqlite3 *db = nullptr;
            sqlite3_open(path.c_str(), &db);
            const int result =
                sqlite3_exec(db, "SELECT count(*) FROM meta", nullptr, nullptr, nullptr);
            sqlite3_close(db);
            return result == SQLITE_BUSY;
        }));
    host::release(hold);
    ASSERT_TRUE(soon([&] { return reader.done.load(); }));
    EXPECT_EQ(page.state, Read::ok);
    ASSERT_EQ(page.rows.size(), 300u);
    for (const auto &row : page.rows)
        EXPECT_TRUE(row.id.starts_with("old")) << row.id;
    ASSERT_TRUE(soon([&] { return writer.done.load(); }));
    EXPECT_TRUE(pruned);
    EXPECT_EQ(films(path), sorted_ids(new_rows));
}

// One at a time reads; the other is told that it is busy, and leaves the connection alone.
TEST_F(SourceStoreTest, TwoThreadsShareAReader)
{
    const auto rows = numbered("old", 300);
    first_list(rows);
    std::unique_ptr<SourceStore> store;
    work([&](Job &job) { store = open(path, Role::reader, job); });
    ASSERT_TRUE(store);
    const auto read = [&](Job &job)
    {
        const auto page = store->titles(job, {}, {}, 300);
        EXPECT_TRUE(page.state == Read::ok || page.state == Read::busy);
        EXPECT_EQ(page.rows.size(), page.state == Read::ok ? rows.size() : 0u);
        return page.state;
    };
    const auto hold = host::hold({kJob, "store/read"});
    Beside other(
        [&](Job &job)
        {
            EXPECT_EQ(store->search(job, "item", kAllKinds, {}, 300).state, Read::ok);
            for (int i = 0; i < 100; ++i)
                read(job);
        });
    ASSERT_TRUE(soon([&] { return host::held(hold); }));
    work([&](Job &job) { EXPECT_EQ(read(job), Read::busy); });
    host::release(hold);
    work(
        [&](Job &job)
        {
            for (int i = 0; i < 100; ++i)
                read(job);
        });
    ASSERT_TRUE(soon([&] { return other.done.load(); }));
    work([&](Job &job) { EXPECT_EQ(read(job), Read::ok); });
}

TEST_F(SourceStoreTest, UncleanFileIsCheckedThenSetAside)
{
    const auto rows = numbered("old", 3000);
    first_list(rows);
    {
        const Traced traced;
        EXPECT_EQ(films(path).size(), 3000u);
        EXPECT_EQ(Traced::running("quick_check"), 0u); // it was closed well
    }
    const auto hold = host::hold({kJob, "store/chunk"});
    Beside writer(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            (void)(store && save(*store, job, Kind::movies, numbered("new", 100)));
        });
    ASSERT_TRUE(soon([&] { return host::held(hold); }));
    const auto whole = crash_copy(), damaged = crash_copy();
    host::release(hold);
    ASSERT_TRUE(soon([&] { return writer.done.load(); }));
    const Traced traced;
    EXPECT_EQ(films(whole), sorted_ids(rows));
    EXPECT_EQ(Traced::running("quick_check"), 1u);
    EXPECT_EQ(films(whole), sorted_ids(rows)); // found whole: not again
    EXPECT_EQ(Traced::running("quick_check"), 1u);

    const auto size = fs::file_size(damaged);
    {
        std::fstream file(damaged, std::ios::in | std::ios::out | std::ios::binary);
        file.seekp(static_cast<std::streamoff>(size / 4));
        const std::string noise(size / 2, '\x5a');
        file.write(noise.data(), static_cast<std::streamsize>(noise.size()));
    }
    std::ofstream(damaged + ".bad") << "from before";
    std::ofstream(damaged + ".bad-journal") << "from before";
    const auto before = files();
    work([&](Job &job) { EXPECT_EQ(opening(damaged, Role::reader, job), Opened::damaged); });
    EXPECT_EQ(files(), before); // a reader leaves it to a writer
    EXPECT_EQ(fs::file_size(damaged), size);
    work(
        [&](Job &job)
        {
            const auto store = open(damaged, Role::writer, job);
            ASSERT_TRUE(store);
            EXPECT_EQ(fs::file_size(damaged + ".bad"), size);
            EXPECT_FALSE(fs::exists(damaged + ".bad-journal"));
            EXPECT_TRUE(save(*store, job, Kind::movies, rows));
        });
    EXPECT_EQ(films(damaged), sorted_ids(rows));
    // Not a database at all.
    std::ofstream(dir + "/text") << std::string(5000, 'x');
    work(
        [&](Job &job)
        {
            EXPECT_EQ(opening(dir + "/text", Role::reader, job), Opened::damaged);
            EXPECT_TRUE(open(dir + "/text", Role::writer, job));
        });
    EXPECT_TRUE(fs::exists(dir + "/text.bad"));
}

TEST_F(SourceStoreTest, FingerprintMismatchDiscards)
{
    const auto rows = numbered("film", 20);
    first_list(rows);
    EXPECT_EQ(films(path), sorted_ids(rows)); // the top bit came back
    work(
        [&](Job &job)
        {
            // An open reader is closed before its file goes, and finds the new one afterwards.
            const auto old_reader = open(path, Role::reader, job);
            EXPECT_EQ(old_reader->titles(job, {}).state, Read::ok);
            const auto store = open(path, Role::writer, job, kSource + 1);
            ASSERT_TRUE(store);
            EXPECT_EQ(old_reader->titles(job, {}).state, Read::none);
            ASSERT_TRUE(save(*store, job, Kind::movies, numbered("other", 5)));
            EXPECT_EQ(old_reader->titles(job, {}).state, Read::none); // another source's
            EXPECT_EQ(open(path, Role::reader, job, kSource + 1)->titles(job, {}).rows.size(), 5u);
        });
    // A reader of the old source, late: the new one's list stays.
    const auto before = files();
    work([&](Job &job) { EXPECT_EQ(opening(path, Role::reader, job), Opened::other_source); });
    EXPECT_EQ(files(), before);
    work(
        [&](Job &job)
        {
            EXPECT_EQ(open(path, Role::reader, job, kSource + 1)->titles(job, {}).rows.size(), 5u);
            EXPECT_TRUE(open(path, Role::writer, job)); // it saves nothing: the file is back
            EXPECT_EQ(opening(path, Role::reader, job, kSource + 1), Opened::ok);
            ASSERT_TRUE(save(*open(path, Role::writer, job), job, Kind::movies, rows));
            EXPECT_EQ(opening(path, Role::reader, job, kSource + 1), Opened::other_source);
        });
    EXPECT_EQ(number(path, "SELECT count(*) FROM title"), std::ssize(rows));
}

TEST_F(SourceStoreTest, FullDriveAbandonsTheGeneration)
{
    const auto rows = numbered("old", 2500);
    first_list(rows);
    work(
        [&](Job &job)
        {
            {
                const io_vfs::Scope io;
                const auto store = open(path, Role::writer, job);
                const auto writer = store->write(Kind::movies, 2000, job);
                ASSERT_TRUE(writer);
                EXPECT_TRUE(stage(*writer, numbered("new", 2500)));
                io_vfs::fail_from = io_vfs::counts.writes + io_vfs::counts.syncs + 3;
                EXPECT_FALSE(order(*writer));
                EXPECT_EQ(writer->fault(), Fault::full);
                EXPECT_EQ(writer->order_chunk(), Step::failed);
                EXPECT_FALSE(writer->flip());
                io_vfs::fail_from = 0;
            }
            EXPECT_EQ(clean(path), 1); // and is: what failed was taken back whole
            const auto again = open(path, Role::writer, job);
            ASSERT_TRUE(again);
            EXPECT_EQ(all_titles(*again, job), sorted_ids(rows));
            EXPECT_EQ(again->info(job, Kind::movies).gen, 1);
            EXPECT_TRUE(again->prune(job));
        });
    EXPECT_EQ(number(path, "SELECT count(*) FROM title"), 2500);
}

TEST_F(SourceStoreTest, AFirstGenerationThatNeverFlippedIsDeleted)
{
    const auto cut = [&](Kind kind)
    {
        work(
            [&](Job &job)
            {
                const auto store = open(path, Role::writer, job);
                const auto writer = store->write(kind, 1000, job);
                ASSERT_TRUE(stage(*writer, numbered("cut", 100)));
                ASSERT_TRUE(order(*writer));
            });
    };
    cut(Kind::movies);
    std::ofstream(path + "-journal"); // one left with it goes too
    const auto before = files();
    work([&](Job &job) { EXPECT_EQ(opening(path, Role::reader, job), Opened::none); });
    EXPECT_EQ(files(), before); // a reader leaves it to a writer
    EXPECT_EQ(number(path, "SELECT count(*) FROM title"), 100);
    work([&](Job &job) { EXPECT_TRUE(open(path, Role::writer, job)); });
    EXPECT_EQ(number(path, "SELECT count(*) FROM title"), 0);
    EXPECT_FALSE(fs::exists(path + "-journal"));
    // With another list saved the file stays, and this one is not there.
    first_list(numbered("live", 10), Kind::live);
    cut(Kind::movies);
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::reader, job);
            ASSERT_TRUE(store);
            EXPECT_EQ(store->info(job, Kind::movies).state, Read::none);
            EXPECT_EQ(store->titles(job, {}).state, Read::none);
            EXPECT_EQ(store->channels(job, {}).rows.size(), 10u);
        });
}

TEST_F(SourceStoreTest, WordColumnsHoldLargeGenerations)
{
    constexpr std::int64_t kLarge = std::int64_t{1} << 33;
    first_list(numbered("old", 30));
    change(path, "UPDATE meta SET value=8589934591 WHERE key='gen'");
    const auto rows = numbered("new", 40);
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            ASSERT_TRUE(save(*store, job, Kind::movies, rows));
            EXPECT_EQ(store->info(job, Kind::movies).gen, kLarge);
            EXPECT_EQ(found(*store, job, "new"), sorted_ids(rows));
            EXPECT_TRUE(found(*store, job, "old").empty());
            ASSERT_TRUE(store->prune(job));
            EXPECT_EQ(found(*store, job, "item"), sorted_ids(rows));
        });
    EXPECT_EQ(number(path, "SELECT count(*) FROM word WHERE gen=8589934592"), 41);
    EXPECT_EQ(number(path, "SELECT count(*) FROM word"), 41);
}

TEST_F(SourceStoreTest, WordSearchDrivesFromTheLongestWord)
{
    std::vector<Title> rows;
    for (int i = 0; i < 400; ++i)
        rows.push_back(
            title("id" + std::to_string(i), "red " + std::string(i % 40 ? "lamp" : "lantern") +
                                                " " + std::to_string(1000 + i)));
    first_list(rows);
    const Traced traced;
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::reader, job);
            // As the start of a word; the number is longer, but numbers are not in the index.
            EXPECT_EQ(found(*store, job, "red lante 1").size(), 10u);
            EXPECT_EQ(found(*store, job, "red lante 1040"), std::vector<std::string>{"id40"});
            EXPECT_TRUE(found(*store, job, "ed lante").empty());
        });
    EXPECT_GT(Traced::running("FROM word WHERE gen=1 AND w>='lante"), 0u);
    EXPECT_EQ(Traced::running("FROM word WHERE gen=1 AND w>='red"), 0u);
    EXPECT_EQ(Traced::running("FROM word WHERE gen=1 AND w>='1"), 0u);
    EXPECT_EQ(Traced::running("FROM word WHERE gen=1 AND w='red"), 0u);
}

TEST_F(SourceStoreTest, TwoLetterQueriesUseTheNamePrefix)
{
    std::vector<Title> rows, expected;
    for (int i = 0; i < 300; ++i)
        rows.push_back(title("id" + std::to_string(i),
                             std::string(i % 3 ? "ab" : "ba") + std::to_string(i) + " abc"));
    std::copy_if(rows.begin(), rows.end(), std::back_inserter(expected),
                 [](const Title &row) { return row.fold.starts_with("ba"); });
    first_list(rows);
    const Traced traced;
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::reader, job);
            EXPECT_EQ(found(*store, job, "ba"), sorted_ids(expected));
            // The other 200 come first by name: none of them is read, but to find the place.
            EXPECT_LT(Traced::running("title t WHERE gen=1 AND rank="), 200u);
            EXPECT_EQ(found(*store, job, "b", kAllKinds, 7), sorted_ids(expected));
            EXPECT_EQ(found(*store, job, "abc").size(), 300u);
        });
    // Only the three letters read the words; two begin at the name index.
    EXPECT_EQ(Traced::running("FROM word WHERE gen=1 AND w>='b"), 0u);
    EXPECT_GT(Traced::running("FROM word WHERE gen=1 AND w>='abc"), 0u);
}

TEST_F(SourceStoreTest, NoOffsetInAnyStatement)
{
    ASSERT_GT(SourceStore::statements().size(), 35u);
    for (std::string sql : SourceStore::statements())
    {
        std::transform(sql.begin(), sql.end(), sql.begin(),
                       [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        EXPECT_EQ(sql.find("OFFSET"), std::string::npos) << sql;
    }
}

class SourceStoreUiThread : public UiThreadChecked
{
};
TEST_F(SourceStoreUiThread, NeverOpenedOnTheUiThread)
{
    char pattern[] = "/tmp/prosperotv-source-store-XXXXXX";
    const std::string dir = mkdtemp(pattern), path = dir + "/a.sqlite3";
    const auto only_disk = [](const char *site)
    {
        const auto violations = ptv::jobs::take_violations();
        ASSERT_EQ(violations.size(), 1u) << site;
        EXPECT_EQ(violations[0].what, ptv::jobs::Block::disk_bulk);
        EXPECT_EQ(violations[0].site, site);
    };
    Job job;
    EXPECT_FALSE(SourceStore::open(path, kSource, Role::writer, job));
    only_disk("SourceStore::open");
    EXPECT_FALSE(fs::exists(path));
    std::unique_ptr<SourceStore> store;
    work(
        [&](Job &other)
        {
            store = SourceStore::open(path, kSource, Role::writer, other);
            ASSERT_TRUE(store && save(*store, other, Kind::movies, numbered("film", 5)));
        });
    EXPECT_TRUE(ptv::jobs::take_violations().empty());
    EXPECT_EQ(store->titles(job, {}).state, Read::failed);
    only_disk("SourceStore::titles");
    EXPECT_FALSE(store->write(Kind::movies, 1, job));
    only_disk("SourceStore::write");
    EXPECT_FALSE(store->prune(job));
    only_disk("SourceStore::prune");
    EXPECT_FALSE(SourceStore::remove(path, job));
    only_disk("SourceStore::remove");
    work([&](Job &) { store.reset(); });
    fs::remove_all(dir);
}

// ---- beyond the plan's list ----

// Random names against a search done by hand, page by page, over all three lists.
TEST_F(SourceStoreTest, SearchesInNameOrderAndMissesNothing)
{
    std::mt19937 random(7);
    std::vector<std::string> vocabulary;
    for (int i = 0; i < 400; ++i)
    {
        std::string word;
        for (unsigned length = 3 + random() % 5; word.size() < length;)
            word += static_cast<char>('a' + random() % 3);
        vocabulary.push_back(word);
    }
    std::map<Kind, std::vector<Title>> lists;
    unsigned next = 0;
    for (const auto kind : {Kind::live, Kind::movies, Kind::series})
        for (int i = 0; i < 700; ++i)
        {
            std::string fold;
            for (unsigned word = 0, words = 1 + random() % 4; word < words; ++word)
                fold += (word ? " " : "") + vocabulary[random() % vocabulary.size()];
            lists[kind].push_back(title("id" + std::to_string(next++), fold));
        }
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            for (const auto &[kind, rows] : lists)
                ASSERT_TRUE(save(*store, job, kind, rows));
            for (const std::string query :
                 {"aaa", "abc", "ab", "a", "cba bc", "aab b", "abca aab", "zzz", "bbb aaa cc"})
                for (const KindMask kinds : {kAllKinds, mask(Kind::movies)})
                {
                    std::vector<Title> expected;
                    for (const auto &[kind, rows] : lists)
                        for (const auto &row : rows)
                        {
                            const bool matches =
                                query.size() <= 2
                                    ? row.fold.starts_with(query)
                                    : std::ranges::all_of(
                                          split(query),
                                          [&](const auto &start)
                                          {
                                              return std::ranges::any_of(
                                                  row.words, [&](const auto &word)
                                                  { return word.starts_with(start); });
                                          });
                            if ((kinds & mask(kind)) && matches)
                                expected.push_back(row);
                        }
                    for (const unsigned limit : {7u, 50u})
                        EXPECT_EQ(found(*store, job, query, kinds, limit), sorted_ids(expected))
                            << query << " " << limit;
                    const auto count = store->count(job, query, kinds);
                    EXPECT_EQ(count.state, Read::ok);
                    if (count.more)
                        EXPECT_LE(count.matches, 250u);
                    else
                        EXPECT_EQ(count.matches, expected.size()) << query;
                    if (expected.size() > 250)
                        EXPECT_TRUE(count.more) << query;
                }
        });
}

// More words than it merges: the titles are read in turn, and the order and the rows are the same.
TEST_F(SourceStoreTest, APrefixOfVeryManyWordsStillFindsAll)
{
    std::vector<Title> rows, expected;
    for (int i = 0; i < 4000; ++i)
    {
        rows.push_back(title("id" + std::to_string(i),
                             (i % 2 ? "zz" : "") + std::string("far") + std::to_string(i) + "x"));
        if (i % 2 == 0)
            expected.push_back(rows.back());
    }
    first_list(rows);
    const Traced traced;
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::reader, job);
            EXPECT_EQ(found(*store, job, "far"), sorted_ids(expected));
            const auto count = store->count(job, "far", kAllKinds);
            EXPECT_EQ(count.matches, 250u);
            EXPECT_TRUE(count.more);
        });
    EXPECT_EQ(Traced::running("FROM word WHERE gen=1 AND w='far"), 0u);
}

// 1,000 candidates without a match end a page: it says so, and the next one goes on from there.
TEST_F(SourceStoreTest, ALongSearchEndsInPartialPages)
{
    std::vector<Title> rows;
    for (int i = 0; i < 2600; ++i)
        rows.push_back(
            title("id" + std::to_string(10000 + i),
                  "common " + std::to_string(10000 + i) + (i == 10 || i == 2500 ? " rare" : "")));
    first_list(rows);
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::reader, job);
            const std::string query = "common rar";
            auto page = store->search(job, query, kAllKinds);
            EXPECT_TRUE(page.partial);
            EXPECT_TRUE(page.more);
            ASSERT_EQ(page.rows.size(), 1u);
            EXPECT_EQ(page.rows[0].id, "id10010");
            EXPECT_EQ(page.next.id, "id10999");
            page = store->search(job, query, kAllKinds, page.next);
            EXPECT_TRUE(page.partial);
            EXPECT_TRUE(page.rows.empty());
            page = store->search(job, query, kAllKinds, page.next);
            EXPECT_FALSE(page.partial);
            EXPECT_FALSE(page.more);
            ASSERT_EQ(page.rows.size(), 1u);
            EXPECT_EQ(page.rows[0].id, "id12500");
            const auto count = store->count(job, query, kAllKinds);
            EXPECT_EQ(count.matches, 1u);
            EXPECT_TRUE(count.more);
        });
}

// A sign of more than one byte parts two words, though the fold looks like one there.
TEST_F(SourceStoreTest, AWordAfterALongSignIsFound)
{
    first_list({title("id1", "far\u2192lantern 7"), title("id2", "far lantern"),
                title("id3", "far xlantern"), title("id4", "far \u00e9lantern")});
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::reader, job);
            const std::vector<std::string> both = {"id2", "id1"};
            EXPECT_EQ(found(*store, job, "far lant"), both);
            EXPECT_EQ(found(*store, job, "lantern fa"), both);
            EXPECT_EQ(found(*store, job, "lant"), both);
            EXPECT_EQ(found(*store, job, "Lantern 7"), std::vector<std::string>{"id1"});
        });
}

// Numbers are not in the word index: beside a word they are checked, alone they are looked for
// at the start of names, and the answer says so.
TEST_F(SourceStoreTest, NumbersAreFoundOrTheAnswerSaysNot)
{
    first_list({title("only", "1907"), title("starts", "1907 lanterns"),
                title("ends", "quarry 1907"), title("other", "quarry 1908"),
                title("mixed", "2b quarry")});
    EXPECT_EQ(number(path, "SELECT count(*) FROM word WHERE w GLOB '[0-9]*'"), 1); // 2b
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::reader, job);
            const auto page = store->search(job, " 1907 ", kAllKinds);
            EXPECT_TRUE(page.starts_only);
            ASSERT_EQ(page.rows.size(), 2u);
            EXPECT_EQ(page.rows[0].id, "only");
            EXPECT_EQ(page.rows[1].id, "starts");
            EXPECT_EQ(found(*store, job, "190").size(), 2u);
            EXPECT_TRUE(store->count(job, "1907", kAllKinds).starts_only);
            const auto beside = store->search(job, "1907 quar", kAllKinds);
            EXPECT_FALSE(beside.starts_only);
            ASSERT_EQ(beside.rows.size(), 1u);
            EXPECT_EQ(beside.rows[0].id, "ends");
            EXPECT_EQ(found(*store, job, "2b qua"), std::vector<std::string>{"mixed"});
            EXPECT_TRUE(store->search(job, "  ", kAllKinds).rows.empty());
            EXPECT_TRUE(store->search(job, "-", kAllKinds).rows.empty());
        });
}

TEST_F(SourceStoreTest, CategoriesLettersAndNewestPageInOrder)
{
    std::mt19937 random(3);
    std::vector<Title> rows;
    for (int i = 0; i < 500; ++i)
        rows.push_back(title("id" + std::to_string(i),
                             std::string(1, static_cast<char>('a' + random() % 26)) + "x" +
                                 std::to_string(random() % 50),
                             i % 3, 1000 + random() % 9)); // many of the same moment
    rows.push_back(rows.front());                          // listed twice
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            ASSERT_TRUE(save(*store, job, Kind::movies, rows));
            ASSERT_TRUE(save(*store, job, Kind::live, rows));
            rows.pop_back();
            std::vector<Title> second;
            std::copy_if(rows.begin(), rows.end(), std::back_inserter(second),
                         [](const Title &row) { return row.cat == 1; });
            for (const unsigned limit : {1u, 7u, 50u})
            {
                EXPECT_EQ(all_titles(*store, job, {}, limit), sorted_ids(rows));
                EXPECT_EQ(all_titles(*store, job, {Kind::movies, 1}, limit), sorted_ids(second));
                EXPECT_EQ(all_ids([&](const Key &after)
                                  { return store->channels(job, {{}, true}, after, limit); }),
                          sorted_ids(rows));
                EXPECT_EQ(all_ids([&](const Key &after)
                                  { return store->channels(job, {1, true}, after, limit); }),
                          sorted_ids(second));
                std::sort(
                    second.begin(), second.end(), [](const Title &a, const Title &b)
                    { return std::tie(b.added, a.fold, a.id) < std::tie(a.added, b.fold, b.id); });
                std::vector<std::string> newest;
                for (const auto &row : second)
                    newest.push_back(row.id);
                EXPECT_EQ(all_titles(*store, job, {Kind::movies, 1, true}, limit), newest);
            }
            const auto jump = store->titles(job, {}, Key::at_letter("m"), 1);
            ASSERT_EQ(jump.rows.size(), 1u);
            const auto first =
                std::ranges::min(rows, {}, [](const Title &row)
                                 { return std::tuple(row.fold < "m", row.fold, row.id); });
            EXPECT_EQ(jump.rows[0].id, first.id);
            EXPECT_EQ(store->titles(job, {Kind::movies, {}, true}).state, Read::failed);
        });
}

TEST_F(SourceStoreTest, RowsComeBackAsTheyWereSaved)
{
    // One channel in two countries and in none that is known; its key has the top bit set.
    const std::string kNames[] = {"UK: Lantern Bay FHD", "US: Lantern Bay", "Lantern Bay"};
    const auto kCopy = ptv::channel_copy_key(kNames[2]).key;
    ASSERT_NE(kCopy >> 63, 0u);
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            const auto save_channels = [&](std::uint64_t saved, bool third)
            {
                const std::vector<AltIn> alts = {{"http://a.invalid/1", "First"},
                                                 {"http://a.invalid/2", "Second"}};
                const std::string extra("\0\1\2", 3);
                std::vector<ChannelIn> in(third ? 4 : 3);
                auto &one = in[0];
                one.id = "c1";
                one.name = kNames[0];
                one.cat = 4;
                one.number = 9;
                one.logo = "http://a.invalid/l";
                one.url = "http://a.invalid/u";
                one.tvg_id = "tvg";
                one.tvg_name = "Tvg";
                one.extra = extra;
                one.alts = alts;
                in[1].id = "c2";
                in[1].name = kNames[1];
                in[2].id = "c3";
                in[2].name = kNames[2];
                if (third)
                {
                    in[3].id = "c4";
                    in[3].name = "Quarry";
                }
                const auto writer =
                    store->write(Kind::live, saved, job,
                                 {Origin::copied, third, std::string("\0known", 6), "extra"});
                const std::vector<CategoryRow> cats = {{4, "Group", 2, 1, 0}};
                ASSERT_TRUE(writer->categories(cats));
                ASSERT_TRUE(writer->stage(std::span<const ChannelIn>(in)));
                ASSERT_TRUE(order(*writer) && writer->flip());
            };
            save_channels(100, false);
            save_channels(200, true);
            ASSERT_TRUE(store->prune(job));
            const auto page = store->channels(job, {{}, true});
            ASSERT_EQ(page.rows.size(), 4u);
            const auto &one = page.rows[2]; // after "lantern bay" and "quarry"
            EXPECT_EQ(one.id, "c1");
            EXPECT_EQ(one.name, kNames[0]);
            EXPECT_EQ(one.fold, ptv::fold_word(kNames[0]));
            EXPECT_EQ(one.copy.key, kCopy);
            EXPECT_EQ(one.copy.quality, ptv::kQualityFullHd);
            EXPECT_EQ(one.copy.country, "uk");
            EXPECT_EQ(one.cat, 4);
            EXPECT_EQ(one.number, 9);
            EXPECT_EQ(one.logo + one.url + one.tvg_id + one.tvg_name,
                      "http://a.invalid/lhttp://a.invalid/utvgTvg");
            EXPECT_EQ(one.extra, std::string("\0\1\2", 3));
            ASSERT_EQ(one.alts.size(), 2u);
            EXPECT_EQ(one.alts[1].url + one.alts[1].group, "http://a.invalid/2Second");
            EXPECT_EQ(one.first_seen, 100); // carried over
            EXPECT_EQ(page.rows[1].id, "c4");
            EXPECT_EQ(page.rows[1].first_seen, 200);
            // Every country's rows for the key; copy_groups() tells them apart.
            const auto copies = store->by_copy_key(job, kCopy);
            ASSERT_EQ(copies.rows.size(), 3u);
            std::vector<ptv::CopyItem> bucket;
            for (const auto &row : copies.rows)
                bucket.push_back({row.copy, 1, row.tvg_id});
            const auto groups = ptv::copy_groups(bucket);
            ASSERT_EQ(groups.size(), 3u);
            EXPECT_EQ(groups[0].country + groups[1].country + groups[2].country, "ukus");
            const auto cats = store->categories(job, Kind::live);
            ASSERT_EQ(cats.rows.size(), 1u);
            EXPECT_EQ(cats.rows[0].name, "Group");
            const auto note = store->info(job, Kind::live).note;
            EXPECT_EQ(note.origin, Origin::copied);
            EXPECT_TRUE(note.behind);
            EXPECT_EQ(note.known, std::string("\0known", 6));
            EXPECT_EQ(note.extra, "extra");

            const Details details{"m1", "Plot", "Cast", "Genre", "Poster", true};
            ASSERT_TRUE(store->save_details(job, {&details, 1}));
            ASSERT_EQ(store->details(job, "m1").rows.size(), 1u);
            EXPECT_EQ(store->details(job, "m1").rows[0].plot, "Plot");
            EXPECT_TRUE(store->details(job, "m2").rows.empty());
            std::vector<EpisodeRow> episodes = {{2, 1, "e3", "", "", "", ""},
                                                {1, 2, "e2", "", "", "", ""},
                                                {1, 1, "e1", "First", "still", "mkv", "Plot"}};
            ASSERT_TRUE(store->save_episodes(job, "s1", 1, episodes));
            episodes.pop_back();
            ASSERT_TRUE(store->save_episodes(job, "s1", 2, episodes));
            ASSERT_TRUE(store->prune(job));
            const auto read = store->episodes(job, "s1");
            ASSERT_EQ(read.rows.size(), 2u);
            EXPECT_EQ(read.rows[0].id, "e2");
            EXPECT_EQ(store->episodes(job, "s2").state, Read::none);
        });
    EXPECT_EQ(number(path, "SELECT count(*) FROM episode"), 2);
    EXPECT_EQ(number(path, "SELECT count(*) FROM alt"), 2);
    EXPECT_EQ(number(path, "SELECT count(*) FROM cat"), 1);
}

TEST_F(SourceStoreTest, CursorsAndIdsReadTheCurrentList)
{
    std::vector<Title> rows;
    for (int i = 0; i < 230; ++i)
    {
        // Two spellings of each: one norm.
        rows.push_back(
            title("id" + std::to_string(i), (i % 2 ? "f " : "f") + std::to_string(i / 2)));
        if (i % 3)
            rows.back().tmdb = i % 40;
    }
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            ASSERT_TRUE(save(*store, job, Kind::movies, rows));
            ASSERT_TRUE(save(*store, job, Kind::series, {title("s1", "show")}));
            const auto drain = [&](SourceStore::Cursor cursor)
            {
                std::vector<SourceStore::Cursor::Item> items;
                for (std::size_t before = 1; before != items.size();)
                {
                    before = items.size();
                    EXPECT_EQ(cursor.next(job, &items, 9), Read::ok);
                }
                return items;
            };
            const auto tmdb = drain(store->by_tmdb(Kind::movies));
            EXPECT_EQ(tmdb.size(), 153u);
            const auto fold = [&](const auto &item)
            { return rows[std::stoul(item.id.substr(2))].fold; };
            EXPECT_TRUE(std::ranges::is_sorted(tmdb, {}, [&](const auto &item)
                                               { return std::tuple(item.tmdb, fold(item)); }));
            const auto norm = drain(store->by_norm(Kind::movies));
            ASSERT_EQ(norm.size(), 230u);
            for (std::size_t i = 0; i < norm.size(); i += 2) // together, whatever the order
            {
                EXPECT_EQ(norm[i].norm, norm[i + 1].norm);
                EXPECT_LT(fold(norm[i]), fold(norm[i + 1]));
            }
            auto cut = store->by_norm(Kind::movies);
            std::vector<SourceStore::Cursor::Item> items;
            EXPECT_EQ(cut.next(job, &items, 9), Read::ok);
            rows.erase(rows.begin()); // id0
            ASSERT_TRUE(save(*store, job, Kind::movies, rows));
            EXPECT_EQ(cut.next(job, &items, 9), Read::changed);
            // Not pruned: the old generation's rows are there, and are not answers.
            std::vector<std::string> names = {"s1", "id0", "gone"};
            for (int i = 100; i > 0; --i)
                names.push_back("id" + std::to_string(i));
            const std::vector<std::string_view> ids(names.begin(), names.end());
            const auto read = store->by_ids(job, ids);
            EXPECT_EQ(read.state, Read::ok);
            ASSERT_EQ(read.rows.size(), 101u);
            EXPECT_EQ(read.rows[0].kind, Kind::series);
            EXPECT_EQ(read.rows[1].id, "id100");
            EXPECT_EQ(read.rows[100].id, "id1");
        });
}

TEST_F(SourceStoreTest, RemoveTakesTheJournalAndClosesReaders)
{
    first_list(numbered("film", 5));
    std::ofstream(path + ".sort") << "a killed save's";
    work(
        [&](Job &job)
        {
            const auto reader = open(path, Role::reader, job);
            EXPECT_EQ(reader->titles(job, {}).state, Read::ok);
            for (const auto suffix : {"-journal", ".bad", ".bad-journal", ".sort"})
                std::ofstream(path + suffix) << "left";
            EXPECT_TRUE(SourceStore::remove(path, job));
            EXPECT_TRUE(fs::is_empty(dir));
            EXPECT_EQ(reader->titles(job, {}).state, Read::none);
            EXPECT_FALSE(open(path, Role::reader, job));
            EXPECT_FALSE(fs::exists(path)); // asking made none
        });
    std::ofstream(path + "-journal") << "left"; // a journal alone is not the new file's
    first_list(numbered("film", 6));
    EXPECT_EQ(films(path).size(), 6u);
}

TEST_F(SourceStoreTest, ALetGoReadEndsBetweenBatches)
{
    std::vector<Title> rows;
    for (int i = 0; i < 1000; ++i)
        rows.push_back(title("id" + std::to_string(i), "common " + std::to_string(i)));
    first_list(rows);
    ptv::jobs::Scheduler jobs(nullptr);
    const auto hold = host::hold({kJob, "store/read", 0, 3});
    Page<SearchRow> page;
    const auto job = std::make_shared<Job>(
        [&](Job &self)
        {
            const auto store = open(path, Role::reader, self);
            page = store->search(self, "common rare", kAllKinds);
        });
    jobs.run_now(job);
    ASSERT_TRUE(soon([&] { return host::held(hold); }));
    jobs.cancel(job);
    host::release(hold);
    ASSERT_TRUE(soon([&] { return job->ended(); }));
    EXPECT_EQ(page.state, Read::cancelled);
    EXPECT_TRUE(page.rows.empty());
    const ptv::jobs::AllowBlocking end("test");
    jobs.shutdown();
}

// ---- the provider's order, hashes, sorting and the file's size ----

TEST_F(SourceStoreTest, ChannelsKeepTheProvidersOrder)
{
    std::vector<Title> rows;
    for (int i = 0; i < 300; ++i)
        rows.push_back(title("id" + std::to_string(i), "name" + std::to_string(i * 37 % 100),
                             i / 7 % 3));      // names thrice
    rows.insert(rows.begin() + 200, rows[10]); // listed again: the first place counts
    rows.push_back(rows[0]);
    first_list(rows, Kind::live);
    rows.pop_back();
    rows.erase(rows.begin() + 200);
    std::vector<Title> second;
    std::copy_if(rows.begin(), rows.end(), std::back_inserter(second),
                 [](const Title &row) { return row.cat == 1; });
    const auto ids = [](const std::vector<Title> &from)
    {
        std::vector<std::string> list;
        for (const auto &row : from)
            list.push_back(row.id);
        return list;
    };
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::reader, job);
            const auto all = [&](const ChannelQuery &query, unsigned limit) {
                return all_ids([&](const Key &after)
                               { return store->channels(job, query, after, limit); });
            };
            for (const unsigned limit : {1u, 7u, 50u})
            {
                EXPECT_EQ(all({}, limit), ids(rows));
                EXPECT_EQ(all({1}, limit), ids(second));
                EXPECT_EQ(all({{}, true}, limit), sorted_ids(rows));
                EXPECT_EQ(all({1, true}, limit), sorted_ids(second));
            }
            const auto page = store->channels(job, {}, {}, 500);
            ASSERT_EQ(page.rows.size(), 300u);
            EXPECT_EQ(page.rows[10].pos, 10);
            EXPECT_EQ(page.rows[199].pos, 199);
            EXPECT_EQ(page.rows[200].pos, 201); // the gap the second mention left
        });
}

// The provider's order can change between two pages; ChannelQuery says what a reader sees then.
TEST_F(SourceStoreTest, TheProvidersOrderGoesOnAcrossAFlip)
{
    const auto list = [](const std::string &letters)
    {
        std::vector<Title> rows;
        for (const char c : letters) // every name the same: the id tells them apart
            rows.push_back(title(std::string(1, c), "twin"));
        return rows;
    };
    const auto rest =
        [&](const std::string &before, const std::string &after, const ChannelQuery &query = {})
    {
        std::string seen;
        work(
            [&](Job &job)
            {
                const auto store = open(path, Role::writer, job);
                ASSERT_TRUE(save(*store, job, Kind::live, list(before)));
                const auto page = store->channels(job, query, {}, 3);
                ASSERT_EQ(page.rows.size(), 3u);
                ASSERT_TRUE(save(*store, job, Kind::live, list(after)));
                ASSERT_TRUE(store->prune(job));
                for (const auto &id :
                     all_ids([&](const Key &at) { return store->channels(job, query, at, 2); },
                             page.next))
                    seen += id;
            });
        return seen;
    };
    EXPECT_EQ(rest("abcdefg", "abcdefg"), "defg");
    EXPECT_EQ(rest("abcdefg", "xyabcdefg"), "defg"); // it follows the last one, c
    EXPECT_EQ(rest("abcdefg", "dabcefg"), "efg");    // d moved before it: missed
    EXPECT_EQ(rest("abcdefg", "bcdaefg"), "daefg");  // a moved after it: twice
    EXPECT_EQ(rest("abcdefg", "abdefg"), "efg");     // c is gone: from the old place, d missed
    EXPECT_EQ(rest("abcdefg", "abxdefg"), "defg");   // another took its place
    EXPECT_EQ(rest("abcdefg", "gfedcba"), "ba");
    EXPECT_EQ(rest("abcdefg", "ab"), "");
    EXPECT_EQ(rest("gfedcba", "abcdefg", {{}, true}), "defg"); // by name nothing is missed
}

// Rows made to share a hash: ids find their own title, and two norms never mix or come apart.
TEST_F(SourceStoreTest, SharedHashesMixNothing)
{
    std::vector<Title> rows;
    for (char letter = 'a'; letter < 'u'; ++letter)
        for (const auto rest : {"lan tern", "lan x", "lantern"}) // the first and last are one norm
            rows.push_back(title("id" + std::to_string(rows.size()), letter + std::string(rest)));
    for (int i = 60; i < 80; ++i) // and one name many times
        rows.push_back(title("id" + std::to_string(i), "blantern"));
    first_list(rows);
    // All of a to h under one norm hash, and every id under one.
    change(path, "UPDATE entry SET a=77 WHERE ix=5 AND at IN "
                 "(SELECT rank FROM title WHERE fold<'i')");
    change(path, "UPDATE entry SET a=(SELECT min(a) FROM entry WHERE ix=1) WHERE ix=1");
    const auto shared = number(path, "SELECT count(*) FROM entry WHERE ix=5 AND a=77");
    EXPECT_EQ(shared, 44);
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::reader, job);
            for (const unsigned limit : {1u, 3u, 500u})
            {
                std::vector<SourceStore::Cursor::Item> items;
                auto cursor = store->by_norm(Kind::movies);
                for (std::size_t before = 1; before != items.size();)
                {
                    before = items.size();
                    ASSERT_EQ(cursor.next(job, &items, limit), Read::ok);
                }
                std::set<std::string> ids, norms;
                for (std::size_t i = 0; i < items.size(); ++i)
                {
                    EXPECT_TRUE(ids.insert(items[i].id).second);
                    EXPECT_EQ(items[i].norm,
                              ptv::norm_title(rows[std::stoul(items[i].id.substr(2))].fold));
                    if (i == 0 || items[i].norm != items[i - 1].norm)
                        EXPECT_TRUE(norms.insert(items[i].norm).second) << "came apart";
                }
                EXPECT_EQ(ids.size(), rows.size());
                EXPECT_EQ(norms.size(), 40u);
            }
            // Only the one id whose hash is the shared one is looked for there: it is found among
            // all the others, and no other's title is given for it.
            unsigned found = 0;
            for (const auto &row : rows)
            {
                const std::string_view id = row.id;
                const auto read = store->by_ids(job, {&id, 1});
                EXPECT_EQ(read.state, Read::ok);
                for (const auto &title : read.rows)
                    EXPECT_EQ(title.id, row.id);
                found += static_cast<unsigned>(read.rows.size());
            }
            EXPECT_EQ(found, 1u);
        });
}

// Numbers of every size and sign, in the index's order: what is sorted as bytes sorts as they do.
TEST_F(SourceStoreTest, KeysOfAnySizeComeInOrder)
{
    std::vector<Title> rows;
    std::vector<std::int64_t> added = {0, 1, -1, 255, 256, -256, -257, 65535, INT64_MAX, INT64_MIN};
    for (int bit = 3; bit < 63; bit += 3)
        for (const std::int64_t near : {-1, 0, 1})
        {
            added.push_back((std::int64_t{1} << bit) + near);
            added.push_back(-(std::int64_t{1} << bit) + near);
        }
    for (std::size_t i = 0; i < added.size(); ++i)
        for (const std::int64_t cat : {std::int64_t{-5}, INT64_MIN, INT64_MAX})
            rows.push_back(title("id" + std::to_string(rows.size()), "x", cat, added[i]));
    first_list(rows);
    std::sort(added.rbegin(), added.rend());
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::reader, job);
            for (const std::int64_t cat : {std::int64_t{-5}, INT64_MIN, INT64_MAX})
            {
                std::vector<std::int64_t> read;
                Key after;
                for (bool more = true; more;)
                {
                    const auto page = store->titles(job, {Kind::movies, cat, true}, after, 7);
                    ASSERT_EQ(page.state, Read::ok);
                    for (const auto &row : page.rows)
                        read.push_back(row.added);
                    after = page.next;
                    more = page.more;
                }
                EXPECT_EQ(read, added);
            }
        });
}

// More rows than are sorted in memory, in batches of any size, some longer than a block; then the
// drive is full while they are put aside.
TEST_F(SourceStoreTest, RowsAreSortedInRunsBesideTheFile)
{
    std::vector<Title> rows;
    for (unsigned i = 0; i < 9000; ++i)
        rows.push_back(title("id" + std::to_string(i),
                             "name" + std::to_string(i * 2654435761u % 100000), i % 5, i));
    const std::string logo(400, 'l'), long_logo(30000, 'm');
    const auto stage_some = [&](SourceStore::Writer &writer)
    {
        for (std::size_t at = 0; at < rows.size();)
        {
            std::vector<TitleIn> in;
            for (const auto end = std::min(rows.size(), at * 2 + 1); at < end; ++at)
            {
                auto &to = in.emplace_back();
                to.id = rows[at].id;
                to.name = rows[at].fold;
                to.cat = rows[at].cat;
                to.logo = at % 1000 ? logo : long_logo;
            }
            if (!writer.stage(std::span<const TitleIn>(in)))
                return false;
        }
        return true;
    };
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            {
                const auto writer = store->write(Kind::movies, 1000, job);
                ASSERT_TRUE(writer && stage_some(*writer));
                EXPECT_TRUE(fs::exists(path + ".sort"));
                ASSERT_TRUE(order(*writer) && writer->flip());
                EXPECT_FALSE(fs::exists(path + ".sort"));
            }
            EXPECT_EQ(all_titles(*store, job, {}, 500), sorted_ids(rows));
            EXPECT_EQ(store->by_ids(job, std::vector<std::string_view>{"id1000"}).rows.at(0).logo,
                      long_logo);
        });
    for (const std::uint64_t more : {2u, 9u, 200u})
        work(
            [&](Job &job)
            {
                const io_vfs::Scope io;
                const auto store = open(path, Role::writer, job);
                {
                    const auto writer = store->write(Kind::movies, 2000, job);
                    io_vfs::fail_from = io_vfs::counts.writes + io_vfs::counts.syncs + more;
                    EXPECT_FALSE(stage_some(*writer));
                    EXPECT_EQ(writer->fault(), Fault::full);
                    EXPECT_FALSE(writer->flip());
                }
                io_vfs::fail_from = 0;
                EXPECT_FALSE(fs::exists(path + ".sort"));
                EXPECT_EQ(store->info(job, Kind::movies).gen, 1);
            });
    EXPECT_EQ(films(path), sorted_ids(rows));
}

// One list beside its successor is all the room it ever takes, and a smaller list gives some back.
TEST_F(SourceStoreTest, TheFileStopsGrowing)
{
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            ASSERT_TRUE(save(*store, job, Kind::live, numbered("live", 3000)));
            std::vector<std::uintmax_t> sizes;
            for (int round = 0; round < 6; ++round)
            {
                ASSERT_TRUE(save(*store, job, Kind::movies, numbered("film", 20000)));
                ASSERT_TRUE(store->prune(job));
                sizes.push_back(fs::file_size(path));
            }
            EXPECT_LT(sizes[1], sizes[0] * 2 + 1024 * 1024);
            for (std::size_t round = 2; round < sizes.size(); ++round)
                EXPECT_LE(sizes[round], sizes[1] + 256 * 1024) << round;
            const auto small = numbered("small", 1000);
            ASSERT_TRUE(save(*store, job, Kind::movies, small));
            ASSERT_TRUE(store->prune(job));
            EXPECT_LT(fs::file_size(path), sizes.back() / 2);
            EXPECT_EQ(all_titles(*store, job), sorted_ids(small));
            EXPECT_EQ(
                all_ids([&](const Key &after) { return store->channels(job, {{}, true}, after); }),
                sorted_ids(numbered("live", 3000)));
        });
    EXPECT_EQ(
        number(path, "SELECT count(*) FROM pragma_integrity_check WHERE integrity_check='ok'"), 1);
}

// Let go at each step in turn, among them those that shrink the file: the next prune ends it.
TEST_F(SourceStoreTest, APruneLetGoGoesOnLater)
{
    const auto rows = numbered("small", 500);
    first_list(numbered("large", 45000));
    first_list(rows);
    ptv::jobs::Scheduler jobs(nullptr);
    unsigned cuts = 0, shrank = 0;
    for (std::atomic<bool> done{false}; !done && cuts < 100;)
    {
        const auto before = fs::file_size(path);
        const auto hold = host::hold({kJob, "store/prune", 0, 1}); // one step goes through
        const auto job = std::make_shared<Job>(
            [&](Job &self)
            {
                const auto store = open(path, Role::writer, self);
                done = store && store->prune(self);
            });
        jobs.run_now(job);
        ASSERT_TRUE(soon([&] { return host::held(hold) || job->ended(); }));
        if (!job->ended())
            jobs.interrupt_one(job);
        host::release(hold);
        ASSERT_TRUE(soon([&] { return job->ended(); }));
        EXPECT_EQ(number(path, "SELECT value FROM meta WHERE key='clean'"), 1);
        EXPECT_LE(fs::file_size(path), before);
        shrank += !done && fs::file_size(path) < before;
        EXPECT_EQ(films(path), sorted_ids(rows));
        ++cuts;
    }
    EXPECT_GT(cuts, 12u);
    EXPECT_GE(shrank, 2u);
    EXPECT_LT(cuts, 100u);
    EXPECT_EQ(number(path, "SELECT count(*) FROM title"), 500);
    EXPECT_EQ(number(path, "SELECT count(*) FROM entry"), 2000);
    EXPECT_EQ(number(path, "SELECT count(*) FROM word"), 504);
    const ptv::jobs::AllowBlocking end("test");
    jobs.shutdown();
}

// ---- opening, refusing and replacing ----

// Channels whose ids share a hash: each keeps its own first_seen, and a page follows its own.
TEST_F(SourceStoreTest, SharedHashesKeepAChannelsPlace)
{
    const auto list = [](const std::string &letters)
    {
        std::vector<Title> rows;
        for (const char c : letters)
            rows.push_back(title(std::string(1, c), "twin"));
        return rows;
    };
    const auto share = [&]
    {
        change(path, "UPDATE entry SET a=(SELECT e.a FROM entry e JOIN channel c ON c.gen=e.gen "
                     "AND c.pos=e.at WHERE e.ix=1 AND c.id='g') WHERE ix=1");
    };
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            ASSERT_TRUE(save(*store, job, Kind::live, list("abcdef"), 100));
            ASSERT_TRUE(save(*store, job, Kind::live, list("abcdefg"), 200));
            ASSERT_TRUE(store->prune(job));
        });
    share();
    work([&](Job &job)
         { ASSERT_TRUE(save(*open(path, Role::writer, job), job, Kind::live, list("gabcdef"))); });
    share();
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::reader, job);
            const auto page = store->channels(job, {}, {{}, "g", 0, 4}, 1); // it was fifth
            ASSERT_EQ(page.rows.size(), 1u);
            EXPECT_EQ(page.rows[0].id, "a");
            EXPECT_EQ(store->channels(job, {}, {}, 1).rows.at(0).first_seen, 200);
        });
}

TEST_F(SourceStoreTest, AReadersOpenWritesNothing)
{
    const auto rows = numbered("film", 300);
    first_list(rows);
    std::ofstream(path + ".sort") << "a killed save's";
    const auto before = files();
    work(
        [&](Job &job)
        {
            const io_vfs::Scope io;
            {
                const auto store = open(path, Role::reader, job);
                ASSERT_TRUE(store);
                EXPECT_EQ(all_titles(*store, job), sorted_ids(rows));
            }
            EXPECT_EQ(io_vfs::counts.writes + io_vfs::counts.syncs, 0u);
            EXPECT_EQ(opening(dir + "/none", Role::reader, job), Opened::none);
        });
    EXPECT_EQ(files(), before);
    work([&](Job &job) { EXPECT_TRUE(open(path, Role::writer, job)); });
    EXPECT_FALSE(fs::exists(path + ".sort")); // the writer's to delete
}

TEST_F(SourceStoreTest, AFullDriveStillOpensAWholeFile)
{
    const auto rows = numbered("film", 300);
    first_list(rows);
    for (const bool closed : {true, false})
        for (const auto role : {Role::reader, Role::writer})
        {
            if (!closed)
                change(path, "UPDATE meta SET value=0 WHERE key='clean'");
            work(
                [&](Job &job)
                {
                    const io_vfs::Scope io;
                    io_vfs::fail_from = 1;
                    const auto store = open(path, role, job);
                    ASSERT_TRUE(store) << closed;
                    EXPECT_EQ(all_titles(*store, job), sorted_ids(rows));
                });
            EXPECT_EQ(clean(path), closed);
        }
    EXPECT_EQ(files().size(), 1u);
}

// Another writer in the file, which only a second process could be now: what it may have deleted
// is never made the current list.
TEST_F(SourceStoreTest, ASaveSomeoneElseWroteIntoIsAbandoned)
{
    const auto rows = numbered("old", 100);
    first_list(rows);
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            const auto writer = store->write(Kind::movies, 2000, job);
            ASSERT_TRUE(writer && stage(*writer, numbered("new", 6000)));
            ASSERT_EQ(writer->order_chunk(), Step::more);
            change(path, "DELETE FROM title WHERE gen=2 AND rank<1000");
            ASSERT_TRUE(order(*writer));
            EXPECT_FALSE(writer->flip());
            EXPECT_EQ(writer->fault(), Fault::failed);
        });
    EXPECT_EQ(films(path), sorted_ids(rows));
}

TEST_F(SourceStoreTest, NoFlipBeforeTheLastChunk)
{
    const auto rows = numbered("old", 100), new_rows = numbered("new", 4100);
    first_list(rows);
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            const auto writer = store->write(Kind::movies, 2000, job);
            ASSERT_TRUE(writer && stage(*writer, new_rows));
            auto step = Step::more;
            for (int chunks = 0; step == Step::more && chunks < 100; ++chunks)
            {
                EXPECT_FALSE(writer->flip());
                EXPECT_EQ(store->info(job, Kind::movies).gen, 1);
                step = writer->order_chunk();
            }
            ASSERT_EQ(step, Step::done);
            const io_vfs::Scope io;
            EXPECT_TRUE(writer->flip());
        });
    EXPECT_EQ(films(path), sorted_ids(new_rows));
}

// Its journal is synced twice, before and after its length is written: a power cut can't undo half.
TEST_F(SourceStoreTest, AFlipIsSyncedInFull)
{
    work(
        [&](Job &job)
        {
            const io_vfs::Scope io;
            const auto store = open(path, Role::writer, job);
            const auto writer = store->write(Kind::movies, 2000, job);
            ASSERT_TRUE(writer && stage(*writer, numbered("film", 100)));
            const auto syncs = [&](const auto &act)
            {
                const auto before = io_vfs::counts.syncs;
                act();
                return io_vfs::counts.syncs - before;
            };
            EXPECT_EQ(syncs([&] { EXPECT_EQ(writer->order_chunk(), Step::more); }), 2u);
            ASSERT_TRUE(order(*writer));
            EXPECT_EQ(syncs([&] { EXPECT_TRUE(writer->flip()); }), 3u);
        });
}

struct Sleepless : host::Clock
{
    Sleepless()
    {
        host::set_clock(this);
    }
    ~Sleepless()
    {
        host::set_clock(nullptr);
    }
    std::atomic<unsigned> sleeps{0};
    std::atomic<bool> stay{false}; // a sleep lasts until it is false
    void *thread_start(void *(*)(void *), void *, std::size_t) override
    {
        return nullptr;
    }
    int thread_join(void *) override
    {
        return -1;
    }
    int thread_detach(void *) override
    {
        return -1;
    }
    void sleep_ms(unsigned) override
    {
        ++sleeps;
        EXPECT_TRUE(soon([&] { return !stay.load(); }));
    }
    std::uint64_t unix_time() override
    {
        return 1000;
    }
    std::uint64_t monotonic_us() override
    {
        return 1000;
    }
};

// The first reader checks a file that was not closed; the others who open it wait for that, not
// for ever, and what they are told is not that it failed.
TEST_F(SourceStoreTest, OthersWaitForAReadersCheck)
{
    first_list(numbered("film", 50));
    change(path, "UPDATE meta SET value=0 WHERE key='clean'");
    ptv::jobs::Scheduler jobs(nullptr);
    std::atomic<bool> go{false};
    auto let_go = Opened::failed;
    Sleepless *waiting = nullptr;
    const auto job = std::make_shared<Job>(
        [&](Job &self)
        {
            EXPECT_TRUE(soon([&] { return go.load(); }));
            let_go = opening(path, Role::writer, self);
            const auto slept = waiting->sleeps.load();
            EXPECT_FALSE(SourceStore::remove(path, self));
            EXPECT_EQ(waiting->sleeps, slept); // let go: it does not wait
        });
    jobs.run_now(job); // the clock below starts no threads
    {
        Sleepless clock;
        waiting = &clock;
        const auto check = host::hold({kJob, "store/check"});
        auto first = Opened::failed, second = Opened::failed;
        Beside reader([&](Job &job) { first = opening(path, Role::reader, job); });
        ASSERT_TRUE(soon([&] { return host::held(check); }));
        work(
            [&](Job &job)
            {
                EXPECT_EQ(opening(path, Role::writer, job), Opened::busy);
                EXPECT_EQ(opening(path, Role::reader, job), Opened::busy);
                EXPECT_FALSE(SourceStore::remove(path, job));
            });
        clock.sleeps = 0;
        clock.stay = true;
        go = true;
        ASSERT_TRUE(soon([&] { return clock.sleeps == 1; }));
        jobs.interrupt_one(job);
        clock.stay = false;
        ASSERT_TRUE(soon([&] { return job->ended(); }));
        EXPECT_EQ(let_go, Opened::cancelled);
        clock.sleeps = 0;
        clock.stay = true;
        Beside writer([&](Job &other) { second = opening(path, Role::writer, other); });
        ASSERT_TRUE(soon([&] { return clock.sleeps == 1; }));
        host::release(check);
        ASSERT_TRUE(soon([&] { return reader.done.load(); }));
        clock.stay = false;
        ASSERT_TRUE(soon([&] { return writer.done.load(); }));
        EXPECT_EQ(first, Opened::ok);
        EXPECT_EQ(second, Opened::ok);
    }
    EXPECT_EQ(clean(path), 1);
    const ptv::jobs::AllowBlocking end("test");
    jobs.shutdown();
}

// A reader opened beside a writer that is let go in its check is not told "busy" for ever.
TEST_F(SourceStoreTest, AReaderIsToldWhenNobodyChecksTheFile)
{
    first_list(numbered("film", 3000));
    change(path, "UPDATE meta SET value=0 WHERE key='clean'");
    ptv::jobs::Scheduler jobs(nullptr);
    const auto check = host::hold({kJob, "store/check"});
    auto result = Opened::ok;
    const auto job =
        std::make_shared<Job>([&](Job &self) { result = opening(path, Role::writer, self); });
    jobs.run_now(job);
    ASSERT_TRUE(soon([&] { return host::held(check); }));
    std::unique_ptr<SourceStore> reader;
    work(
        [&](Job &other)
        {
            reader = open(path, Role::reader, other);
            ASSERT_TRUE(reader);
            EXPECT_EQ(reader->titles(other, {}).state, Read::busy);
        });
    jobs.interrupt_one(job);
    host::release(check);
    ASSERT_TRUE(soon([&] { return job->ended(); }));
    EXPECT_EQ(result, Opened::cancelled);
    work(
        [&](Job &other)
        {
            EXPECT_EQ(reader->titles(other, {}).state, Read::failed);
            EXPECT_EQ(opening(path, Role::reader, other), Opened::ok);
            EXPECT_EQ(reader->titles(other, {}).state, Read::ok);
            reader.reset();
        });
    const ptv::jobs::AllowBlocking end("test");
    jobs.shutdown();
}

// A commit that waits for a reader, let go or until its time is up: the transaction was taken back
// whole, and the file needs no check.
TEST_F(SourceStoreTest, ACommitThatWaitedInVainLeavesTheFileClean)
{
    std::vector<Title> rows;
    for (int i = 0; i < 1000; ++i)
        rows.push_back(title("id" + std::to_string(i), "common " + std::to_string(i)));
    first_list(rows);
    for (const auto expected : {Fault::cancelled, Fault::busy})
    {
        ptv::jobs::Scheduler jobs(nullptr);
        const auto chunk = host::hold({kJob, "store/chunk"});
        auto fault = Fault::none;
        const auto job = std::make_shared<Job>(
            [&](Job &self)
            {
                const auto store = open(path, Role::writer, self);
                const auto writer = store->write(Kind::movies, 2, self);
                EXPECT_TRUE(writer && stage(*writer, numbered("new", 3000)));
                EXPECT_FALSE(order(*writer));
                fault = writer->fault();
            });
        const Traced traced;
        jobs.run_now(job);
        ASSERT_TRUE(soon([&] { return host::held(chunk); }));
        const auto read = host::hold({kJob, "store/read", 0, 2});
        Beside reader(
            [&](Job &other)
            {
                const auto store = open(path, Role::reader, other);
                (void)store->search(other, "common rare", kAllKinds);
            });
        ASSERT_TRUE(soon([&] { return host::held(read); }));
        const auto commits = Traced::running("COMMIT"), rollbacks = Traced::running("ROLLBACK");
        host::release(chunk);
        ASSERT_TRUE(soon([&] { return Traced::running("COMMIT") > commits; }));
        if (expected == Fault::cancelled)
            jobs.interrupt_one(job);
        ASSERT_TRUE(soon([&] { return Traced::running("ROLLBACK") > rollbacks; }));
        host::release(read);
        ASSERT_TRUE(soon([&] { return job->ended(); }));
        EXPECT_EQ(fault, expected);
        ASSERT_TRUE(soon([&] { return reader.done.load(); }));
        EXPECT_EQ(clean(path), 1);
        const ptv::jobs::AllowBlocking end("test");
        jobs.shutdown();
    }
    EXPECT_EQ(films(path), sorted_ids(rows));
}

TEST_F(SourceStoreTest, APruneKeepsAllThreeLists)
{
    const std::map<Kind, std::vector<Title>> lists = {{Kind::live, numbered("live", 300)},
                                                      {Kind::movies, numbered("film", 200)},
                                                      {Kind::series, numbered("series", 100)}};
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            for (int round = 0; round < 2; ++round)
                for (const auto &[kind, rows] : lists)
                {
                    const auto writer = store->write(kind, 1000, job);
                    const std::vector<CategoryRow> cats = {{0, "Group", 1, 0, 0}};
                    ASSERT_TRUE(writer && writer->categories(cats));
                    ASSERT_TRUE(kind == Kind::live ? stage_channels(*writer, rows)
                                                   : stage(*writer, rows));
                    ASSERT_TRUE(order(*writer) && writer->flip());
                }
            ASSERT_TRUE(store->prune(job));
            for (const auto &[kind, rows] : lists)
            {
                EXPECT_EQ(found(*store, job, "item", mask(kind)), sorted_ids(rows));
                EXPECT_EQ(store->categories(job, kind).rows.size(), 1u);
            }
        });
    EXPECT_EQ(number(path, "SELECT count(*) FROM title"), 300);
    EXPECT_EQ(number(path, "SELECT count(*) FROM channel"), 300);
    EXPECT_EQ(number(path, "SELECT count(*) FROM cat"), 3);
    EXPECT_EQ(number(path, "SELECT count(DISTINCT gen) FROM entry"), 3);
}

// A file that can't give pages back: prune() ends all the same.
TEST_F(SourceStoreTest, APruneEndsWhenTheFileCannotShrink)
{
    first_list(numbered("large", 45000));
    change(path, "PRAGMA auto_vacuum=NONE;VACUUM");
    ASSERT_EQ(number(path, "PRAGMA auto_vacuum"), 0);
    const auto rows = numbered("small", 500);
    first_list(rows);
    ptv::jobs::Scheduler jobs(nullptr);
    std::atomic<bool> pruned{false};
    const auto job = std::make_shared<Job>(
        [&](Job &self) { pruned = open(path, Role::writer, self)->prune(self); });
    jobs.run_now(job);
    EXPECT_TRUE(soon([&] { return job->ended(); }));
    jobs.interrupt_one(job);
    EXPECT_TRUE(soon([&] { return job->ended(); }));
    EXPECT_TRUE(pruned);
    EXPECT_GT(number(path, "PRAGMA freelist_count"), 256);
    EXPECT_EQ(films(path), sorted_ids(rows));
    const ptv::jobs::AllowBlocking end("test");
    jobs.shutdown();
}

// A list saved with keys of another version is not read, and the next save makes it good; the
// other lists, details and episodes don't mind.
TEST_F(SourceStoreTest, AListWithOtherKeysIsStaleUntilItIsSavedAgain)
{
    const auto rows = numbered("live", 60), titles = numbered("film", 40);
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            ASSERT_TRUE(save(*store, job, Kind::live, rows, 100));
            ASSERT_TRUE(save(*store, job, Kind::movies, titles, 100));
            ASSERT_TRUE(save(*store, job, Kind::series, numbered("series", 30), 100));
            const EpisodeRow episode{1, 1, "e1", "First", "", "", ""};
            ASSERT_TRUE(store->save_episodes(job, "s1", 1, {&episode, 1}));
            const Details details{"m1", "Plot", "", "", "", true};
            ASSERT_TRUE(store->save_details(job, {&details, 1}));
        });
    change(path, "UPDATE list SET keys=keys+1 WHERE name NOT IN ('movies','series')");
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            ASSERT_TRUE(store);
            const auto info = store->info(job, Kind::live);
            EXPECT_EQ(info.state, Read::stale);
            EXPECT_EQ(info.saved, 100u);
            for (const bool by_name : {false, true})
            {
                const auto page = store->channels(job, {{}, by_name});
                EXPECT_EQ(page.state, Read::stale);
                EXPECT_TRUE(page.rows.empty());
            }
            EXPECT_EQ(store->categories(job, Kind::live).state, Read::stale);
            EXPECT_EQ(store->by_copy_key(job, 1).state, Read::stale);
            EXPECT_EQ(store->search(job, "item", mask(Kind::live)).state, Read::stale);
            EXPECT_EQ(store->count(job, "item", mask(Kind::live)).state, Read::stale);
            // The others are read, and a search over all says which was not.
            EXPECT_EQ(all_titles(*store, job), sorted_ids(titles));
            const auto page = store->search(job, "item", kAllKinds, {}, 100);
            EXPECT_EQ(page.state, Read::ok);
            EXPECT_EQ(page.rows.size(), 70u);
            EXPECT_EQ(page.stale, mask(Kind::live));
            EXPECT_EQ(store->count(job, "item", kAllKinds).stale, mask(Kind::live));
            EXPECT_EQ(store->episodes(job, "s1").rows.size(), 1u);
            EXPECT_EQ(store->details(job, "m1").rows.size(), 1u);

            auto more = rows;
            more.push_back(title("late", "late"));
            ASSERT_TRUE(save(*store, job, Kind::live, more, 200));
            ASSERT_TRUE(store->prune(job));
            const auto read = store->channels(job, {}, {}, 100);
            EXPECT_EQ(read.state, Read::ok);
            ASSERT_EQ(read.rows.size(), 61u);
            for (const auto &row : read.rows)
                EXPECT_EQ(row.first_seen, row.id == "late" ? 200 : 100) << row.id;
            EXPECT_EQ(store->search(job, "item", kAllKinds).stale, 0u);
        });
    change(path, "UPDATE list SET keys=keys+1 WHERE name='movies'");
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::reader, job);
            ASSERT_TRUE(store);
            EXPECT_EQ(store->titles(job, {}).state, Read::stale);
            std::vector<SourceStore::Cursor::Item> items;
            auto tmdb = store->by_tmdb(Kind::movies), norm = store->by_norm(Kind::movies);
            EXPECT_EQ(tmdb.next(job, &items), Read::stale);
            EXPECT_EQ(norm.next(job, &items), Read::stale);
            const auto id = titles[0].id, other = numbered("series", 1)[0].id;
            const std::vector<std::string_view> ids = {id, other};
            const auto read = store->by_ids(job, ids);
            EXPECT_EQ(read.state, Read::ok);
            EXPECT_EQ(read.stale, mask(Kind::movies));
            ASSERT_EQ(read.rows.size(), 1u);
            EXPECT_EQ(read.rows[0].id, other);
        });
}

// Far more runs than are merged at once: all it holds, SQLite's and the sorter's, stays small.
TEST_F(SourceStoreTest, AHugeSaveStaysWithinItsMemory)
{
#ifdef __SANITIZE_ADDRESS__
    constexpr unsigned kTitles = 34000;
    const std::string logo(7000, 'l');
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            const auto before = __sanitizer_get_current_allocated_bytes();
            std::size_t peak = 0;
            const auto look = [&]
            { peak = std::max(peak, __sanitizer_get_current_allocated_bytes() - before); };
            const auto writer = store->write(Kind::movies, 1000, job);
            for (unsigned at = 0; at < kTitles; at += 500)
            {
                {
                    std::vector<std::string> names;
                    std::vector<TitleIn> in(500);
                    for (unsigned i = at; i < at + 500; ++i)
                        names.push_back("name" + std::to_string(i * 2654435761u));
                    for (std::size_t i = 0; i < in.size(); ++i)
                    {
                        in[i].id = in[i].name = names[i];
                        in[i].logo = logo;
                    }
                    ASSERT_TRUE(writer->stage(std::span<const TitleIn>(in)));
                }
                look();
            }
            auto step = Step::more;
            for (; step == Step::more; look())
                step = writer->order_chunk();
            ASSERT_EQ(step, Step::done);
            ASSERT_TRUE(writer->flip());
            EXPECT_GT(peak, 1024u * 1024);
            EXPECT_LE(peak, 8u * 1024 * 1024);
            std::string last;
            unsigned rows = 0;
            Key after;
            for (bool more = true; more && rows <= kTitles;)
            {
                const auto page = store->titles(job, {}, after, 500);
                ASSERT_EQ(page.state, Read::ok);
                for (const auto &row : page.rows)
                {
                    EXPECT_LT(last, row.fold);
                    last = row.fold;
                    ++rows;
                }
                after = page.next;
                more = page.more;
            }
            EXPECT_EQ(rows, kTitles);
        });
#else
    GTEST_SKIP() << "counts the heap through AddressSanitizer";
#endif
}

// Bytes changed anywhere: a read may fail or find less, and always ends.
TEST_F(SourceStoreTest, DamagedBytesNeverCrashAReader)
{
    first_list(numbered("film", 1500));
    first_list(numbered("live", 700), Kind::live);
    std::mt19937_64 random(5);
    const auto size = fs::file_size(path);
    int usable = 0, failed = 0;
    for (int round = 0; round < 200; ++round)
    {
        const auto copy = crash_copy();
        {
            std::fstream file(copy, std::ios::in | std::ios::out | std::ios::binary);
            for (int bytes = round % 40 + 1; bytes > 0; --bytes)
            {
                file.seekp(static_cast<std::streamoff>(100 + random() % (size - 100)));
                file.put(static_cast<char>(random()));
            }
        }
        work(
            [&](Job &job)
            {
                const auto look = [&](const SourceStore *store)
                {
                    auto worst = Read::ok;
                    for (const std::string query : {"film", "item1", "i", "film 7"})
                    {
                        Key after;
                        for (int pages = 0; pages < 100; ++pages)
                        {
                            const auto page = store->search(job, query, kAllKinds, after, 100);
                            if (page.state == Read::failed)
                                worst = Read::failed;
                            if (page.state != Read::ok || !page.more)
                                break;
                            after = page.next;
                        }
                    }
                    std::vector<SourceStore::Cursor::Item> items;
                    auto cursor = store->by_norm(Kind::movies);
                    for (std::size_t before = 1; before != items.size() && items.size() < 10000;)
                    {
                        before = items.size();
                        const auto state = cursor.next(job, &items, 200);
                        if (state == Read::failed)
                            worst = Read::failed;
                        if (state != Read::ok)
                            break;
                    }
                    return worst;
                };
                auto store = open(copy, Role::reader, job);
                if (!store)
                    return;
                ++usable;
                if (look(store.get()) != Read::failed)
                    return;
                // A writer finds what failed, or it would fail for ever.
                ++failed;
                store.reset();
                ASSERT_TRUE(open(copy, Role::writer, job));
                if ((store = open(copy, Role::reader, job)))
                    EXPECT_NE(look(store.get()), Read::failed) << round;
            });
        fs::remove(copy);
    }
    EXPECT_GT(failed, 5);
    EXPECT_GT(usable, 30);
}

// All of a copy key comes back, whatever a later version adds to it.
TEST_F(SourceStoreTest, CopyKeysComeBackWhole)
{
    const auto parts = [](const ptv::CopyKey &copy)
    {
        const auto &[key, quality, country, weak, lone] =
            copy; // every field: another is compared too
        return std::tuple(key, quality, country, weak, lone);
    };
    struct Names
    {
        const char *name, *tvg_id;
    };
    const std::vector<Names> names = {{"UK: Lantern Bay FHD", ""},
                                      {"Lantern Bay", "lantern.us"},
                                      {"7", ""},
                                      {"UK: 7 HD", "seven.uk"},
                                      {"Qx", ""},
                                      {"4K: 42 +1", ""},
                                      {"#####", ""},
                                      {"## News ##", ""},
                                      {"##### Quarry #####", ""}};
    unsigned weak = 0, lone = 0;
    for (const auto &[name, tvg_id] : names)
    {
        weak += ptv::channel_copy_key(name, tvg_id).weak;
        lone += ptv::channel_copy_key(name, tvg_id).lone;
    }
    ASSERT_GE(weak, 4u);
    ASSERT_LT(weak, names.size());
    ASSERT_EQ(lone, 3u);
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            std::vector<ChannelIn> in(names.size());
            const std::vector<std::string> ids = {"c0", "c1", "c2", "c3", "c4",
                                                  "c5", "c6", "c7", "c8"};
            for (std::size_t i = 0; i < in.size(); ++i)
            {
                in[i].id = ids[i];
                in[i].name = names[i].name;
                in[i].tvg_id = names[i].tvg_id;
            }
            for (int round = 0; round < 2; ++round)
            {
                const auto writer = store->write(Kind::live, 1000, job);
                ASSERT_TRUE(writer && writer->stage(std::span<const ChannelIn>(in)));
                ASSERT_TRUE(order(*writer) && writer->flip());
                for (const bool by_name : {false, true})
                {
                    const auto page = store->channels(job, {{}, by_name});
                    ASSERT_EQ(page.rows.size(), names.size());
                    for (const auto &row : page.rows)
                    {
                        const auto expected = ptv::channel_copy_key(row.name, row.tvg_id);
                        EXPECT_EQ(parts(row.copy), parts(expected)) << row.name;
                        EXPECT_EQ(row.tvg_id, names[static_cast<std::size_t>(row.pos)].tvg_id);
                        const auto copies = store->by_copy_key(job, expected.key);
                        const auto it = std::ranges::find(copies.rows, row.id, &ChannelRow::id);
                        if (expected.lone) // a header is nobody's copy, not even a header's
                        {
                            EXPECT_EQ(copies.state, Read::ok);
                            EXPECT_TRUE(copies.rows.empty()) << row.name;
                            continue;
                        }
                        ASSERT_NE(it, copies.rows.end());
                        EXPECT_EQ(parts(it->copy), parts(expected)) << row.name;
                    }
                }
            }
            // The weak "7" of another source is no copy of this one's.
            const auto seven = ptv::channel_copy_key("7");
            std::vector<ptv::CopyItem> bucket = {{seven, 2, {}}};
            const auto copies = store->by_copy_key(job, seven.key);
            ASSERT_EQ(copies.rows.size(), 2u);
            for (const auto &row : copies.rows)
                bucket.push_back({row.copy, 1, row.tvg_id});
            const auto groups = ptv::copy_groups(bucket);
            const auto alone = std::ranges::find_if(groups, [](const auto &group)
                                                    { return group.members.front() == 0; });
            ASSERT_NE(alone, groups.end());
            EXPECT_EQ(alone->members.size(), 1u);
        });
}

// Marks without a width, letters folded into others, and signs of several bytes in a name: it is
// found by the words of its fold, and by what was written.
TEST_F(SourceStoreTest, FoldedNamesAreFoundAsTheyWereWritten)
{
    const std::vector<std::string> names = {
        "far\u200blantern",            // a zero-width space joins the two
        "far \u202elantern\u202c bay", // in bidi controls
        "far\u2192lantern",            // an arrow parts them
        "far\u2013lantern",            // a dash reads as '-'
        "far\u2503lantern",            // a bar as '|'
        "stra\u00dfe lantern",         // two letters for one
        "\u0623\u062d\u0645\u0631 \u0645\u062f\u0631\u0633\u0629", // alef and teh forms
        "\u0627\u062d\u0645\u0631 \u0645\u062f\u0631\u0633\u0647",
        "\u200f\u200b", // nothing is left of it
    };
    std::vector<Title> rows;
    for (std::size_t i = 0; i < names.size(); ++i)
        rows.push_back(title("id" + std::to_string(i), names[i]));
    first_list(rows);
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::reader, job);
            const auto ids = [&](const std::string &query)
            {
                const auto list = found(*store, job, query);
                return std::set<std::string>(list.begin(), list.end());
            };
            using Ids = std::set<std::string>;
            EXPECT_EQ(ids("lantern"), (Ids{"id1", "id2", "id3", "id4", "id5"}));
            EXPECT_EQ(ids("lan\u200btern"), (Ids{"id1", "id2", "id3", "id4", "id5"}));
            EXPECT_EQ(ids("farlan"), Ids{"id0"});
            EXPECT_EQ(ids("STRASSE"), Ids{"id5"});
            EXPECT_EQ(ids(names[5]), Ids{"id5"});
            EXPECT_EQ(ids(names[6]), (Ids{"id6", "id7"}));
            EXPECT_EQ(ids(names[7]), (Ids{"id6", "id7"}));
            EXPECT_TRUE(ids("\u200b").empty());
            EXPECT_EQ(all_titles(*store, job, {}, 2).size(), names.size());
        });
}

// ---- a plain model of the lists, and random saves, cuts, prunes and reads against it ----

struct ModelRow
{
    std::string id, name, fold, norm;
    std::int64_t cat = 0, added = 0, pos = 0, first_seen = 0;
    std::optional<std::int64_t> tmdb;
    std::vector<std::pair<std::string, std::string>> alts;
    std::vector<std::string> words;
};
bool by_key(const ModelRow &a, const ModelRow &b)
{
    return std::tie(a.fold, a.id) < std::tie(b.fold, b.id);
}
bool stage(SourceStore::Writer &w, Kind kind, const std::vector<ModelRow> &rows, std::size_t batch)
{
    for (std::size_t at = 0; at < rows.size(); at += batch)
    {
        const auto end = std::min(rows.size(), at + batch);
        if (kind == Kind::live)
        {
            std::vector<ChannelIn> in;
            std::vector<std::vector<AltIn>> alts(end - at);
            for (auto i = at; i < end; ++i)
            {
                auto &to = in.emplace_back();
                to.id = rows[i].id;
                to.name = rows[i].name;
                to.cat = rows[i].cat;
                for (const auto &[u, g] : rows[i].alts)
                    alts[i - at].push_back({u, g});
                to.alts = alts[i - at];
            }
            if (!w.stage(std::span<const ChannelIn>(in)))
                return false;
        }
        else
        {
            std::vector<TitleIn> in;
            for (auto i = at; i < end; ++i)
            {
                auto &to = in.emplace_back();
                to.id = rows[i].id;
                to.name = rows[i].name;
                to.cat = rows[i].cat;
                to.added = rows[i].added;
                to.tmdb = rows[i].tmdb;
            }
            if (!w.stage(std::span<const TitleIn>(in)))
                return false;
        }
    }
    return true;
}
struct Model
{
    std::map<Kind, std::optional<std::vector<ModelRow>>> lists; // in provider order, deduplicated
};
std::size_t chars(const std::string &t)
{
    std::size_t n = 0;
    for (unsigned char c : t)
        n += (c >> 6) != 2;
    return n;
}

TEST_F(SourceStoreTest, RandomSavesAndReadsMatchAModel)
{
    const std::vector<std::string> atoms = {"lan",
                                            "lantern",
                                            "lanterns",
                                            "ba",
                                            "b",
                                            "bay",
                                            "Bay",
                                            "BAY",
                                            "quarry",
                                            "1907",
                                            "19",
                                            "2b",
                                            "\u00e9t\u00e9",
                                            "\u00c9T\u00c9",
                                            "\u4e1c\u4eac",
                                            "\u0434\u043e\u043c",
                                            "\u0414\u041e\u041c\u0418\u041a",
                                            "a",
                                            "far",
                                            "farm",
                                            "x",
                                            "0",
                                            "oo",
                                            "\xff\xfe",
                                            "\xc3",
                                            "\u200b",
                                            "lan\u200dtern",
                                            "\u202elantern\u202c",
                                            "stra\u00dfe",
                                            "\u0623\u062d\u0645\u0631",
                                            "\u0627\u062d\u0645\u0631",
                                            "\u0645\u062f\u0631\u0633\u0629",
                                            "\u0645\u062f\u0631\u0633\u0647",
                                            "\u0649",
                                            "\u0640\u064a",
                                            "#####",
                                            "## lan ##"};
    const std::vector<std::string> seps = {" ",      " ",      " ",      "-",      " - ", "\u2013",
                                           ": ",     "  ",     "",       "\u00a0", ".",   "'",
                                           "\u200f", "\u2503", "\u2192", "\ufeff "};
    const std::vector<int> sizes = {0, 1, 2, 63, 64, 65, 127, 128, 129, 130, 191, 193, 300, 520};
    constexpr int kSeeds = 12;
    unsigned checks = 0;
    for (int seed = 1; seed <= kSeeds; ++seed)
    {
        SCOPED_TRACE("seed " + std::to_string(seed));
        std::mt19937_64 rnd(static_cast<std::uint64_t>(seed));
        const auto pick = [&](std::size_t n) { return static_cast<std::size_t>(rnd() % n); };
        fs::remove_all(dir);
        fs::create_directory(dir);
        Model model;
        std::uint64_t now = 1000;
        const auto make_name = [&]
        {
            std::string n;
            for (std::size_t w = 0, c = pick(5); w <= c; ++w)
                n += (w ? seps[pick(seps.size())] : "") + atoms[pick(atoms.size())];
            if (pick(40) == 0)
                n.clear();
            return n;
        };
        const auto make = [&](Kind kind)
        {
            std::vector<ModelRow> rows;
            const auto &was = model.lists[kind];
            const int n = sizes[pick(sizes.size())];
            const char prefix = "cms"[static_cast<int>(kind)];
            for (int i = 0; i < n; ++i)
            {
                ModelRow r;
                if (was && !was->empty() && pick(2))
                {
                    r = (*was)[pick(was->size())];
                    if (pick(6) == 0)
                        r.name = make_name();
                    r.alts.clear();
                }
                else
                {
                    r.id = prefix + std::to_string(pick(100000));
                    r.name = make_name();
                }
                if (pick(3) == 0)
                    r.cat = static_cast<std::int64_t>(pick(4)) - 1;
                r.added = static_cast<std::int64_t>(pick(9)) - 4;
                if (pick(20) == 0)
                    r.added = pick(2) ? INT64_MAX : INT64_MIN;
                r.tmdb = pick(3)
                             ? std::optional<std::int64_t>(static_cast<std::int64_t>(pick(30)) - 2)
                             : std::nullopt;
                if (kind == Kind::live)
                    for (std::size_t a = pick(3); a > 0; --a)
                        r.alts.emplace_back("u" + std::to_string(a), "g" + std::to_string(i));
                r.fold = ptv::fold_word(r.name);
                r.norm = ptv::norm_title(r.name);
                r.words = ptv::title_words(r.name);
                rows.push_back(std::move(r));
            }
            return rows;
        };
        const auto accept = [&](Kind kind, const std::vector<ModelRow> &rows)
        {
            std::set<std::pair<std::string, std::string>> seen;
            std::map<std::string, std::int64_t> first;
            if (model.lists[kind])
                for (const auto &r : *model.lists[kind])
                    first.emplace(r.id, r.first_seen);
            std::vector<ModelRow> kept;
            for (std::size_t i = 0; i < rows.size(); ++i)
                if (seen.insert({rows[i].fold, rows[i].id}).second)
                {
                    kept.push_back(rows[i]);
                    kept.back().pos = static_cast<std::int64_t>(i);
                    const auto it = first.find(rows[i].id);
                    kept.back().first_seen =
                        it == first.end() ? static_cast<std::int64_t>(now) : it->second;
                }
            // one id under two names may carry either name's: compare ids with one row only
            model.lists[kind] = std::move(kept);
        };
        work(
            [&](Job &job)
            {
                auto store = SourceStore::open(path, kSource, Role::writer, job);
                ASSERT_TRUE(store);
                auto reader = SourceStore::open(path, kSource, Role::reader, job);
                std::map<Kind, std::vector<Key>> old_keys;
                for (int step = 0; step < 9; ++step)
                {
                    const auto kind = static_cast<Kind>(pick(3));
                    const auto what = pick(10);
                    ++now;
                    if (what < 6)
                    {
                        const auto rows = make(kind);
                        auto w = store->write(kind, now, job);
                        ASSERT_TRUE(w);
                        ASSERT_TRUE(stage(*w, kind, rows, 1 + pick(400)));
                        ASSERT_TRUE(order(*w));
                        ASSERT_TRUE(w->flip());
                        accept(kind, rows);
                    }
                    else if (what < 8) // cut
                    {
                        const auto rows = make(kind);
                        auto w = store->write(kind, now, job);
                        ASSERT_TRUE(w && stage(*w, kind, rows, 100));
                        for (std::size_t c = pick(6); c > 0; --c)
                            ASSERT_NE(w->order_chunk(), Step::failed);
                    }
                    else
                        ASSERT_TRUE(store->prune(job));
                    if (pick(4) == 0) // closed and opened again
                    {
                        store.reset();
                        store = SourceStore::open(path, kSource, Role::writer, job);
                        ASSERT_TRUE(store);
                        reader = SourceStore::open(path, kSource, Role::reader, job);
                    }
                    for (const auto k : {Kind::live, Kind::movies, Kind::series})
                    {
                        const auto &list = model.lists[k];
                        const auto info = reader->info(job, k);
                        ASSERT_EQ(info.state, list ? Read::ok : Read::none);
                        if (!list)
                            continue;
                        ASSERT_EQ(info.rows, static_cast<std::int64_t>(list->size()));
                        auto sorted = *list;
                        std::sort(sorted.begin(), sorted.end(), by_key);
                        // name order from any key, present, gone or made up
                        std::vector<Key> keys = {{},
                                                 Key::at_letter("b"),
                                                 Key::at_letter("\u4e1c"),
                                                 Key::at_letter("zz"),
                                                 {"lantern", "m5"},
                                                 {"", "m1"}};
                        for (const auto &key : old_keys[k])
                            keys.push_back(key);
                        old_keys[k].clear();
                        for (int i = 0; i < 4 && !sorted.empty(); ++i)
                        {
                            const auto &r = sorted[pick(sorted.size())];
                            keys.push_back({r.fold, r.id});
                            old_keys[k].push_back({r.fold, r.id});
                        }
                        if (!sorted.empty())
                            keys.push_back({sorted.back().fold, sorted.back().id});
                        for (const auto &start : keys)
                            for (int cat = -2; cat < 3; ++cat)
                            {
                                std::vector<std::string> want, got;
                                for (const auto &r : sorted)
                                    if ((cat == -2 || r.cat == cat) &&
                                        std::tie(r.fold, r.id) > std::tie(start.fold, start.id))
                                        want.push_back(r.id);
                                const auto limit = static_cast<unsigned>(1 + pick(70));
                                const std::optional<std::int64_t> c =
                                    cat == -2 ? std::nullopt : std::optional<std::int64_t>(cat);
                                Key at = start;
                                for (bool more = true; more;)
                                {
                                    const auto take = [&](const auto &page)
                                    {
                                        ASSERT_EQ(page.state, Read::ok);
                                        for (const auto &r : page.rows)
                                            got.push_back(r.id);
                                        ASSERT_TRUE(!page.more || page.rows.size() == limit);
                                        at = page.next;
                                        more = page.more;
                                    };
                                    if (k == Kind::live)
                                        take(reader->channels(job, {c, true}, at, limit));
                                    else
                                        take(reader->titles(job, {k, c}, at, limit));
                                    if (HasFatalFailure())
                                        return;
                                }
                                ASSERT_EQ(got, want);
                                ++checks;
                            }
                        if (k == Kind::live) // the provider's order
                        {
                            for (int cat = -2; cat < 3; ++cat)
                            {
                                std::vector<const ModelRow *> want;
                                for (const auto &r : *list)
                                    if (cat == -2 || r.cat == cat)
                                        want.push_back(&r);
                                std::size_t n = 0;
                                Key at;
                                const auto limit = static_cast<unsigned>(1 + pick(70));
                                std::map<std::string, int> ids;
                                for (const auto &r : *list)
                                    ++ids[r.id];
                                for (bool more = true; more;)
                                {
                                    const auto page = reader->channels(
                                        job,
                                        {cat == -2 ? std::nullopt
                                                   : std::optional<std::int64_t>(cat),
                                         false},
                                        at, limit);
                                    ASSERT_EQ(page.state, Read::ok);
                                    for (const auto &r : page.rows)
                                    {
                                        ASSERT_LT(n, want.size());
                                        ASSERT_EQ(r.id, want[n]->id);
                                        ASSERT_EQ(r.name, want[n]->name);
                                        ASSERT_EQ(r.pos, want[n]->pos);
                                        ASSERT_EQ(r.alts.size(), want[n]->alts.size());
                                        for (std::size_t a = 0; a < r.alts.size(); ++a)
                                            ASSERT_EQ(r.alts[a].group, want[n]->alts[a].second);
                                        if (ids[r.id] == 1 && r.first_seen != want[n]->first_seen)
                                            ADD_FAILURE() << "first_seen " << r.first_seen << " "
                                                          << want[n]->first_seen;
                                        ++n;
                                    }
                                    at = page.next;
                                    more = page.more;
                                }
                                ASSERT_EQ(n, want.size());
                                ++checks;
                            }
                            std::set<std::uint64_t> copies;
                            for (std::size_t i = 0; i < list->size(); i += 17)
                                copies.insert(ptv::channel_copy_key((*list)[i].name).key);
                            for (const auto key : copies)
                            {
                                std::vector<Title> want;
                                for (const auto &r : *list)
                                    if (const auto copy = ptv::channel_copy_key(r.name);
                                        copy.key == key && !copy.lone)
                                        want.push_back(title(r.id, r.fold));
                                const auto limit = static_cast<unsigned>(1 + pick(9));
                                ASSERT_EQ(
                                    all_ids(
                                        [&](const Key &after)
                                        { return reader->by_copy_key(job, key, after, limit); }),
                                    sorted_ids(want));
                                ++checks;
                            }
                            continue;
                        }
                        for (int cat = -1; cat < 3; ++cat) // newest
                        {
                            std::vector<ModelRow> want;
                            for (const auto &r : sorted)
                                if (r.cat == cat)
                                    want.push_back(r);
                            std::stable_sort(want.begin(), want.end(),
                                             [](const ModelRow &a, const ModelRow &b)
                                             { return a.added > b.added; });
                            std::size_t n = 0;
                            Key at;
                            for (bool more = true; more;)
                            {
                                const auto page = reader->titles(
                                    job, {k, cat, true}, at, static_cast<unsigned>(1 + pick(9)));
                                ASSERT_EQ(page.state, Read::ok);
                                for (const auto &r : page.rows)
                                {
                                    ASSERT_LT(n, want.size());
                                    ASSERT_EQ(r.id, want[n].id);
                                    ASSERT_EQ(r.added, want[n].added);
                                    ++n;
                                }
                                at = page.next;
                                more = page.more;
                            }
                            ASSERT_EQ(n, want.size());
                            ++checks;
                        }
                        for (const bool norms : {false, true})
                        {
                            auto cursor = norms ? reader->by_norm(k) : reader->by_tmdb(k);
                            std::vector<SourceStore::Cursor::Item> items;
                            for (std::size_t before = 1; before != items.size();)
                            {
                                before = items.size();
                                ASSERT_EQ(
                                    cursor.next(job, &items, static_cast<unsigned>(1 + pick(60))),
                                    Read::ok);
                            }
                            std::multiset<std::string> want, got;
                            for (const auto &r : sorted)
                                if (norms || r.tmdb)
                                    want.insert(r.id);
                            std::set<std::string> done;
                            for (std::size_t i = 0; i < items.size(); ++i)
                            {
                                got.insert(items[i].id);
                                if (i && norms && items[i].norm != items[i - 1].norm)
                                    ASSERT_TRUE(done.insert(items[i - 1].norm).second);
                                if (i && !norms)
                                    ASSERT_LE(items[i - 1].tmdb, items[i].tmdb);
                            }
                            ASSERT_EQ(got, want);
                            ++checks;
                        }
                        std::vector<std::string_view> ids;
                        for (const auto &r : sorted)
                            if (pick(8) == 0)
                                ids.push_back(r.id);
                        const auto rows = reader->by_ids(job, ids);
                        ASSERT_EQ(rows.rows.size(), ids.size());
                        for (std::size_t i = 0; i < ids.size(); ++i)
                            ASSERT_EQ(rows.rows[i].id, ids[i]);
                    }
                    // search
                    for (int q = 0; q < 8; ++q)
                    {
                        std::string query = make_name();
                        if (pick(2))
                        {
                            // Cut between two characters, as anything typed is.
                            const auto &atom = atoms[pick(atoms.size())];
                            auto end = 1 + pick(7);
                            while (end < atom.size() && (atom[end] & 0xC0) == 0x80)
                                ++end;
                            query =
                                atom == "\xff\xfe" || atom == "\xc3" ? "lan" : atom.substr(0, end);
                        }
                        const auto kinds = static_cast<KindMask>(1 + pick(7));
                        const auto words = ptv::title_words(query);
                        auto fold = ptv::fold_word(query);
                        while (!fold.empty() && fold.back() == ' ')
                            fold.pop_back();
                        while (!fold.empty() && fold.front() == ' ')
                            fold.erase(0, 1);
                        const bool digits = std::ranges::all_of(
                            words, [](const auto &w)
                            { return w.find_first_not_of("0123456789") == std::string::npos; });
                        const bool starts = digits || chars(fold) <= 2;
                        std::vector<ModelRow> want;
                        bool any = false;
                        for (const auto &[k, l] : model.lists)
                            if ((kinds & mask(k)) && l)
                            {
                                any = true;
                                for (const auto &r : *l)
                                    if (!fold.empty() && (!starts || r.fold.starts_with(fold)) &&
                                        std::ranges::all_of(words,
                                                            [&](const auto &w) {
                                                                return std::ranges::any_of(
                                                                    r.words,
                                                                    [&](const auto &have) {
                                                                        return have.starts_with(w);
                                                                    });
                                                            }))
                                        want.push_back(r);
                            }
                        std::stable_sort(want.begin(), want.end(), by_key);
                        std::vector<std::string> want_ids, got;
                        for (const auto &r : want)
                            want_ids.push_back(r.id);
                        Key at;
                        const auto limit = static_cast<unsigned>(1 + pick(60));
                        for (bool more = true; more;)
                        {
                            const auto page = reader->search(job, query, kinds, at, limit);
                            ASSERT_EQ(page.state, any || fold.empty() ? Read::ok : Read::none);
                            for (const auto &r : page.rows)
                                got.push_back(r.id);
                            at = page.next;
                            more = page.more;
                        }
                        ASSERT_EQ(got, want_ids) << "query '" << query << "' kinds " << kinds;
                        const auto count = reader->count(job, query, kinds);
                        if (!count.more)
                            ASSERT_EQ(count.matches, want_ids.size());
                        ++checks;
                    }
                }
            });
        if (HasFailure())
            return;
    }
    EXPECT_GT(checks, 5000u);
}

// ---- ends, refusals and full drives ----

// Its .sort file is large and its lock may wait: neither is touched there, and the next writer
// checks the file and sweeps.
TEST_F(SourceStoreUiThread, AWriterDroppedOnTheUiThreadTouchesNoDisk)
{
    char pattern[] = "/tmp/prosperotv-source-store-XXXXXX";
    const std::string dir = mkdtemp(pattern), path = dir + "/a.sqlite3";
    const auto rows = numbered("film", 20);
    Job job;
    std::unique_ptr<SourceStore> store;
    std::unique_ptr<SourceStore::Writer> writer;
    const auto begin = [&](Job &)
    {
        store = SourceStore::open(path, kSource, Role::writer, job);
        ASSERT_TRUE(store && save(*store, job, Kind::movies, rows));
        writer = store->write(Kind::movies, 2000, job);
        ASSERT_TRUE(writer && stage(*writer, numbered("new", 20000)));
    };
    const auto begin_again = [&](Job &)
    {
        writer = store->write(Kind::movies, 2000, job);
        ASSERT_TRUE(writer && stage(*writer, numbered("new", 20000)));
    };
    work(begin);
    ASSERT_TRUE(fs::exists(path + ".sort"));
    const Traced traced;
    {
        const io_vfs::Scope io;
        writer.reset();
        EXPECT_EQ(io_vfs::counts.writes + io_vfs::counts.syncs + io_vfs::counts.reads, 0u);
    }
    EXPECT_TRUE(ptv::jobs::take_violations().empty());
    EXPECT_TRUE(fs::exists(path + ".sort"));
    // The next prune or save of the same store takes it too, though it sorts in memory.
    for (const bool prune : {true, false})
    {
        work(
            [&](Job &)
            {
                EXPECT_TRUE(prune ? store->prune(job) : save(*store, job, Kind::series, rows));
                EXPECT_FALSE(fs::exists(path + ".sort"));
            });
        work(begin_again);
        ASSERT_TRUE(fs::exists(path + ".sort"));
        writer.reset();
    }
    Traced::clear();
    work(
        [&](Job &other)
        {
            store.reset();
            store = SourceStore::open(path, kSource, Role::writer, other);
            ASSERT_TRUE(store);
            EXPECT_EQ(Traced::running("quick_check"), 1u);
            EXPECT_FALSE(fs::exists(path + ".sort"));
            EXPECT_EQ(all_titles(*store, other), sorted_ids(rows));
            store.reset();
            EXPECT_TRUE(SourceStore::open(path, kSource, Role::writer, other));
            EXPECT_EQ(Traced::running("quick_check"), 1u); // once
        });
    fs::remove_all(dir);
}

TEST_F(SourceStoreTest, AFullDriveIsNotCheckedAtEveryStart)
{
    const auto rows = numbered("film", 3000);
    first_list(rows);
    change(path, "UPDATE meta SET value=0 WHERE key='clean'");
    const Traced traced;
    work(
        [&](Job &job)
        {
            const io_vfs::Scope io;
            io_vfs::full = true;
            for (int start = 0; start < 3; ++start) // no store is open in between
            {
                EXPECT_TRUE(open(path, start ? Role::writer : Role::reader, job));
                EXPECT_EQ(Traced::running("quick_check"), 1u);
            }
            // A save that finds no room.
            io_vfs::full = false;
            {
                const auto store = open(path, Role::writer, job);
                const auto writer = store->write(Kind::movies, 2000, job);
                ASSERT_TRUE(writer && stage(*writer, numbered("new", 3000)));
                io_vfs::full = true;
                EXPECT_FALSE(order(*writer));
                EXPECT_EQ(writer->fault(), Fault::full);
            }
            EXPECT_EQ(clean(path), 1);
            {
                const auto store = open(path, Role::writer, job);
                EXPECT_FALSE(store->prune(job));
                auto why = Fault::none;
                EXPECT_FALSE(store->write(Kind::movies, 2000, job, {}, &why));
                EXPECT_EQ(why, Fault::full);
                EXPECT_EQ(all_titles(*store, job), sorted_ids(rows));
            }
            EXPECT_TRUE(open(path, Role::reader, job));
            EXPECT_EQ(Traced::running("quick_check"), 1u);
        });
    EXPECT_EQ(clean(path), 1);
}

// After an error of the drive itself neither a prune nor a later save says the file is whole.
TEST_F(SourceStoreTest, OnlyACheckClearsAFileTheDriveFailedUnder)
{
    const auto rows = numbered("old", 2500), new_rows = numbered("new", 2500);
    unsigned failed = 0, full = 0;
    for (std::uint64_t more = 1; more <= 40; ++more)
    {
        SCOPED_TRACE(more);
        fs::remove(path);
        first_list(rows);
        auto fault = Fault::none;
        work(
            [&](Job &job)
            {
                const io_vfs::Scope io;
                const auto store = open(path, Role::writer, job);
                {
                    const auto writer = store->write(Kind::movies, 2000, job);
                    ASSERT_TRUE(writer && stage(*writer, new_rows));
                    io_vfs::fail_from = io_vfs::counts.writes + io_vfs::counts.syncs + more;
                    if (order(*writer))
                        return;
                    fault = writer->fault();
                    io_vfs::fail_from = 0;
                }
                const auto expected = fault != Fault::failed;
                EXPECT_EQ(clean(path), expected);
                EXPECT_TRUE(store->prune(job));
                EXPECT_EQ(clean(path), expected);
                EXPECT_TRUE(save(*store, job, Kind::movies, new_rows));
                EXPECT_EQ(clean(path), expected);
            });
        if (fault == Fault::none)
            continue;
        ++(fault == Fault::failed ? failed : full);
        const Traced traced;
        EXPECT_EQ(films(path), sorted_ids(new_rows));
        EXPECT_EQ(Traced::running("quick_check"), fault == Fault::failed ? 1u : 0u);
        EXPECT_EQ(clean(path), 1);
    }
    EXPECT_GT(failed, 0u);
    EXPECT_GT(full, 0u);
}

// A file no reader can use is looked at once, not for each: until a writer has it, or it changes.
class SourceStoreRefusal : public SourceStoreTest
{
  protected:
    void aged(int seconds) const
    {
        fs::last_write_time(path, fs::file_time_type::clock::now() - std::chrono::seconds(seconds));
    }
    // Damaged behind its header, and in doubt.
    void damaged()
    {
        first_list(numbered("film", 3000));
        change(path, "UPDATE meta SET value=0 WHERE key='clean'");
        fs::copy_file(path, dir + "/good");
        std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
        file.seekp(static_cast<std::streamoff>(fs::file_size(path) / 4));
        const std::string noise(fs::file_size(path) / 2, '\x5a');
        file.write(noise.data(), static_cast<std::streamsize>(noise.size()));
    }
    // The good one over it: the same file, size and time.
    void replace()
    {
        const auto time = fs::last_write_time(path);
        const auto size = fs::file_size(path);
        fs::copy_file(dir + "/good", path, fs::copy_options::overwrite_existing);
        ASSERT_EQ(fs::file_size(path), size);
        fs::last_write_time(path, time);
    }
};

TEST_F(SourceStoreRefusal, RememberedOnceTheFileIsOld)
{
    damaged();
    struct Age
    {
        int seconds;
        unsigned checks;
    };
    for (const auto &[seconds, checks] : {Age{3600, 1}, Age{10, 1}, Age{0, 3}, Age{-3600, 3}})
    {
        SCOPED_TRACE(seconds);
        aged(seconds);
        const Traced traced;
        work(
            [&](Job &job)
            {
                for (int i = 0; i < 3; ++i)
                    EXPECT_EQ(opening(path, Role::reader, job), Opened::damaged);
            });
        EXPECT_EQ(Traced::running("quick_check"), checks);
    }
}

// Replaced within a tick of the drive's clock, with the header it had: nothing shows it.
TEST_F(SourceStoreRefusal, ASameTickReplacementWithTheSameHeaderIsSeen)
{
    damaged();
    aged(0);
    work(
        [&](Job &job)
        {
            EXPECT_EQ(opening(path, Role::reader, job), Opened::damaged);
            replace();
            EXPECT_EQ(opening(path, Role::reader, job), Opened::ok);
        });
}

// With another header; and one that keeps an old time, which only the header shows.
TEST_F(SourceStoreRefusal, AReplacementWithAnotherHeaderIsSeen)
{
    for (const int seconds : {0, 3600})
    {
        SCOPED_TRACE(seconds);
        fs::remove(path);
        fs::remove(dir + "/good");
        damaged();
        change(dir + "/good", "UPDATE meta SET value=1 WHERE key='clean'");
        aged(seconds);
        work(
            [&](Job &job)
            {
                EXPECT_EQ(opening(path, Role::reader, job), Opened::damaged);
                replace();
                EXPECT_EQ(opening(path, Role::reader, job), Opened::ok);
            });
    }
}

TEST_F(SourceStoreTest, ARefusalIsRememberedUntilTheFileChanges)
{
    const auto rows = numbered("film", 3000);
    first_list(rows);
    const auto old = [&]
    { fs::last_write_time(path, fs::file_time_type::clock::now() - std::chrono::hours(1)); };
    old();
    const Traced traced;
    work(
        [&](Job &job)
        {
            const auto looked = [&] { return Traced::running("PRAGMA application_id"); };
            auto before = looked();
            for (int i = 0; i < 3; ++i)
                EXPECT_EQ(opening(path, Role::reader, job, kSource + 1), Opened::other_source);
            EXPECT_EQ(looked(), before + 1);
            EXPECT_EQ(opening(path, Role::reader, job), Opened::ok); // it is about one source only
            EXPECT_EQ(opening(path, Role::reader, job, kSource + 1), Opened::other_source);
            {
                const auto store = open(path, Role::writer, job, kSource + 1);
                ASSERT_TRUE(store);
            }
            old();
            before = looked();
            for (int i = 0; i < 3; ++i) // the old one is back
                EXPECT_EQ(opening(path, Role::reader, job, kSource + 1), Opened::other_source);
            EXPECT_EQ(looked(), before + 1);
            {
                const auto store = open(path, Role::writer, job, kSource + 1);
                EXPECT_TRUE(open(path, Role::reader, job, kSource + 1));
                ASSERT_TRUE(save(*store, job, Kind::movies, rows));
            }
            EXPECT_EQ(opening(path, Role::reader, job, kSource + 1), Opened::ok);

            // A writer had it since, though nothing of the file shows that.
            old();
            EXPECT_EQ(opening(path, Role::reader, job), Opened::other_source);
            before = looked();
            const auto time = fs::last_write_time(path);
            EXPECT_TRUE(open(path, Role::writer, job, kSource + 1));
            fs::last_write_time(path, time);
            const auto writers = looked() - before;
            EXPECT_EQ(opening(path, Role::reader, job), Opened::other_source);
            EXPECT_EQ(looked(), before + writers + 1);
        });
}

TEST_F(SourceStoreTest, RemoveTriesEveryFile)
{
    first_list(numbered("film", 5));
    fs::create_directory(path + ".bad"); // can't be deleted: something is in it
    std::ofstream(path + ".bad/kept") << "x";
    for (const auto suffix : {"-journal", ".sort"})
        std::ofstream(path + suffix) << "left";
    work(
        [&](Job &job)
        {
            EXPECT_FALSE(SourceStore::remove(path, job));
            EXPECT_EQ(files().size(), 1u);
            fs::remove_all(path + ".bad");
            EXPECT_TRUE(SourceStore::remove(path, job));
        });
}

TEST_F(SourceStoreTest, NoPathIsNoStore)
{
    work(
        [&](Job &job)
        {
            for (const std::string none : {"", "/", ".", "./", "//", "/.."})
                for (const auto role : {Role::reader, Role::writer})
                    EXPECT_EQ(opening(none, role, job), Opened::failed) << none;
            EXPECT_FALSE(SourceStore::remove("", job));
        });
}

TEST_F(SourceStoreTest, ARefusedSaveSaysWhy)
{
    first_list(numbered("film", 5));
    ptv::jobs::Scheduler jobs(nullptr);
    std::shared_ptr<Job> job;
    job = std::make_shared<Job>(
        [&](Job &self)
        {
            const auto store = open(path, Role::writer, self);
            auto why = Fault::none;
            {
                const auto writer = store->write(Kind::movies, 2, self, {}, &why);
                EXPECT_TRUE(writer);
                EXPECT_EQ(why, Fault::none);
                EXPECT_FALSE(store->write(Kind::series, 2, self, {}, &why));
                EXPECT_EQ(why, Fault::failed);
            }
            jobs.interrupt_one(job);
            EXPECT_FALSE(store->write(Kind::movies, 2, self, {}, &why));
            EXPECT_EQ(why, Fault::cancelled);
        });
    jobs.run_now(job);
    ASSERT_TRUE(soon([&] { return job->ended(); }));
    const ptv::jobs::AllowBlocking end("test");
    jobs.shutdown();
}

// Thousands of rows under one key come in pages, by name: none is lost or comes twice, though a
// save in between turns the provider's order round, and adds and takes others.
TEST_F(SourceStoreTest, CopiesComeInPagesAcrossAFlip)
{
    std::vector<Title> rows;
    for (int i = 0; i < 1300; ++i)
        rows.push_back(title("id" + std::to_string(i), "7"));
    first_list(rows, Kind::live);
    const auto key = ptv::channel_copy_key("7").key;
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            EXPECT_EQ(store->by_copy_key(job, key).rows.size(), 500u);
            EXPECT_EQ(store->by_copy_key(job, key, {}, 100000).rows.size(), 500u);
            std::vector<std::string> ids;
            Key after;
            for (int pages = 0; pages < 100; ++pages)
            {
                const auto page = store->by_copy_key(job, key, after, 200);
                ASSERT_EQ(page.state, Read::ok);
                for (const auto &row : page.rows)
                    ids.push_back(row.id);
                after = page.next;
                if (!page.more)
                    break;
                if (pages == 2)
                {
                    std::reverse(rows.begin(), rows.end());
                    rows.push_back(title("another", "Quarry"));
                    ASSERT_TRUE(save(*store, job, Kind::live, rows));
                    ASSERT_TRUE(store->prune(job));
                    rows.pop_back();
                }
            }
            EXPECT_EQ(ids, sorted_ids(rows));
        });
}

TEST_F(SourceStoreTest, ACursorGivesNoMoreThanItSays)
{
    auto rows = numbered("film", 4500);
    for (auto &row : rows)
        row.tmdb = 7; // all under one key
    first_list(rows);
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::reader, job);
            for (auto cursor : {store->by_tmdb(Kind::movies), store->by_norm(Kind::movies)})
            {
                std::vector<SourceStore::Cursor::Item> items;
                EXPECT_EQ(cursor.next(job, &items, 0), Read::ok);
                EXPECT_EQ(items.size(), 1u); // none would be the end
                std::set<std::string> ids;
                for (std::size_t before = 0; before != items.size();)
                {
                    before = items.size();
                    ASSERT_EQ(cursor.next(job, &items, 1000000), Read::ok);
                    EXPECT_LE(items.size() - before, 2000u);
                }
                for (const auto &item : items)
                    EXPECT_TRUE(ids.insert(item.id).second);
                EXPECT_EQ(ids.size(), rows.size());
            }
        });
}

TEST_F(SourceStoreTest, AnIdleReaderGivesItsMemoryBack)
{
    first_list(numbered("film", 20000));
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::reader, job);
            store->rest(); // nothing read yet
            const auto ids = all_titles(*store, job, {}, 500);
            const auto held = sqlite3_memory_used();
            store->rest();
            EXPECT_LT(sqlite3_memory_used(), held - 512 * 1024);
            EXPECT_EQ(all_titles(*store, job, {}, 500), ids);
        });
}

// ---- marking the file clean, in place ----

// What a drive holds after a cut: `log` as far as it came, and of what no sync vouched for yet any
// part: each write whole, not at all, or either half of it, and a deletion or not.
class Drive
{
  public:
    using Files = std::map<std::string, std::string>;
    explicit Drive(Files files) : safe_(std::move(files))
    {
    }
    void add(const io_vfs::Event &event)
    {
        if (event.kind == 's')
        {
            std::erase_if(open_,
                          [&](const auto &earlier)
                          {
                              if (earlier.file == event.file)
                                  put(&safe_, earlier, 0, earlier.data.size());
                              return earlier.file == event.file;
                          });
            return;
        }
        // A file made anew: the one deleted before it is gone.
        if (event.kind == 'w')
            std::erase_if(open_,
                          [&](const auto &earlier)
                          {
                              const bool old = earlier.kind == 'd' && earlier.file == event.file;
                              if (old)
                                  safe_.erase(earlier.file);
                              return old;
                          });
        open_.push_back(event);
    }
    std::size_t open(const std::string &file) const
    {
        return static_cast<std::size_t>(std::count_if(
            open_.begin(), open_.end(), [&](const auto &event) { return event.file == file; }));
    }
    // Every combination of up to four, else all, none, each alone and all but each.
    void each_cut(const std::function<void(const Files &)> &look) const
    {
        const auto count = open_.size();
        const auto make = [&](const std::function<unsigned(std::size_t)> &part)
        {
            auto files = safe_;
            for (std::size_t i = 0; i < count; ++i)
            {
                const auto &event = open_[i];
                const auto half = event.data.size() / 2;
                if (const auto which = part(i); which == 3 || (which && event.kind != 'w'))
                    put(&files, event, 0, event.data.size());
                else if (which != 0)
                    put(&files, event, which == 1 ? 0 : half, half);
            }
            look(files);
        };
        if (count <= 4)
        {
            for (unsigned all = 0; all < 1u << (2 * count); ++all)
                make([&](std::size_t i) { return all >> (2 * i) & 3; });
            return;
        }
        for (const unsigned rest : {0u, 3u})
        {
            make([&](std::size_t) { return rest; });
            for (std::size_t one = 0; one < count; ++one)
                for (const unsigned part : {0u, 1u, 2u, 3u})
                    if (part != rest)
                        make([&](std::size_t i) { return i == one ? part : rest; });
        }
    }

  private:
    static void put(Files *files, const io_vfs::Event &event, std::size_t from, std::size_t bytes)
    {
        if (event.kind == 'd')
        {
            files->erase(event.file);
            return;
        }
        auto &file = (*files)[event.file];
        const auto at = static_cast<std::size_t>(event.at);
        if (event.kind == 't')
            file.resize(at);
        else
        {
            if (file.size() < at + from + bytes)
                file.resize(at + from + bytes);
            file.replace(at + from, bytes, event.data, from, bytes);
        }
    }
    Files safe_;
    std::vector<io_vfs::Event> open_;
};

class SourceStoreMark : public SourceStoreTest
{
  protected:
    const std::vector<Title> old_ = numbered("old", 260), new_ = numbered("new", 240),
                             shows_ = numbered("show", 90);
    using Files = Drive::Files;
    Files files_now() const
    {
        Files now;
        for (const auto &name : {path, path + "-journal"})
            if (std::ifstream file(name, std::ios::binary); file)
                now[name] = std::string(std::istreambuf_iterator<char>(file), {});
        return now;
    }
    struct Way
    {
        const char *name;
        // Prepares, calls `from_here`, then does what marks the file.
        std::function<void(Job &, const std::function<void()> &from_here)> run;
    };
    std::vector<Way> ways()
    {
        const auto unclean = [this] { change(path, "UPDATE meta SET value=0 WHERE key='clean'"); };
        const auto let_go = [this](Job &job, const auto &from_here, bool flipped)
        {
            const auto store = open(path, Role::writer, job);
            ASSERT_TRUE(store);
            if (flipped)
                ASSERT_TRUE(save(*store, job, Kind::movies, old_));
            from_here();
            auto writer = store->write(Kind::movies, 2000, job);
            ASSERT_TRUE(writer && stage(*writer, new_) && order(*writer));
            writer.reset();
        };
        return {{"a reader's check",
                 [=, this](Job &job, const auto &from_here)
                 {
                     unclean();
                     from_here();
                     EXPECT_TRUE(open(path, Role::reader, job));
                 }},
                {"a writer's check",
                 [=, this](Job &job, const auto &from_here)
                 {
                     unclean();
                     from_here();
                     EXPECT_TRUE(open(path, Role::writer, job));
                 }},
                {"a save let go",
                 [=](Job &job, const auto &from_here) { let_go(job, from_here, false); }},
                {"a save let go after another",
                 [=](Job &job, const auto &from_here) { let_go(job, from_here, true); }},
                {"a save that found no room",
                 [this](Job &job, const auto &from_here)
                 {
                     const auto store = open(path, Role::writer, job);
                     from_here();
                     const auto writer = store->write(Kind::movies, 2000, job);
                     ASSERT_TRUE(writer && stage(*writer, numbered("new", 2500)));
                     io_vfs::full = true;
                     EXPECT_FALSE(order(*writer));
                     EXPECT_EQ(writer->fault(), Fault::full);
                 }},
                {"a prune", [this](Job &job, const auto &from_here)
                 {
                     const auto store = open(path, Role::writer, job);
                     ASSERT_TRUE(store && save(*store, job, Kind::movies, new_) &&
                                 save(*store, job, Kind::movies, old_));
                     from_here();
                     EXPECT_TRUE(store->prune(job));
                 }}};
    }
    // From the mark on: the drive is as ever, is full, or takes no journal.
    enum class Room
    {
        enough,
        none,
        no_journal,
    };
    static constexpr const char *kRooms[] = {"", ", no room", ", no journal"};
    // The mark begins with a sync of a file that is synced: that is when the room ends.
    void at_the_mark(Room room, const std::vector<io_vfs::Event> *log = nullptr) const
    {
        io_vfs::before_sync = [this, room, log](const std::string &file)
        {
            if (file != path || log != io_vfs::log) // or not yet
                return;
            if (log)
            {
                const auto last = std::find_if(log->rbegin(), log->rend(), [&](const auto &event)
                                               { return event.file == path; });
                if (last != log->rend() && last->kind != 's')
                    return;
            }
            io_vfs::full |= room == Room::none;
            io_vfs::no_journals |= room == Room::no_journal;
        };
    }
    // Where it begins: the last sync of the file but one.
    std::size_t mark_in(const std::vector<io_vfs::Event> &log) const
    {
        int syncs = 0;
        for (auto i = log.size(); i-- > 0;)
            if (log[i].file == path && log[i].kind == 's' && ++syncs == 2)
                return i;
        return 0;
    }
    // A fresh file, `way` done to it, and what it did to the drive.
    void record(const Way &way, Files *before, std::vector<io_vfs::Event> *log,
                Room room = Room::enough)
    {
        fs::remove(path);
        first_list(shows_, Kind::series);
        first_list(old_);
        log->clear();
        work(
            [&](Job &job)
            {
                const io_vfs::Scope io;
                at_the_mark(room, log);
                way.run(job,
                        [&]
                        {
                            *before = files_now();
                            io_vfs::log = log;
                        });
                io_vfs::log = nullptr;
            });
        std::erase_if(*log, [&](const auto &event)
                      { return !event.file.starts_with(path) || event.file.ends_with(".sort"); });
    }
    // Opens what a cut left: it is whole, and holds the shows and one of `films`.
    void look(const Files &left, const std::vector<std::vector<std::string>> &films, unsigned *set)
    {
        const auto name = dir + "/cut.sqlite3";
        for (const auto &suffix : {"", "-journal"})
        {
            fs::remove(name + suffix);
            if (const auto file = left.find(path + suffix); file != left.end())
                std::ofstream(name + suffix, std::ios::binary) << file->second;
        }
        sqlite3 *db = nullptr;
        ASSERT_EQ(sqlite3_open(name.c_str(), &db), SQLITE_OK);
        sqlite3_stmt *check = nullptr;
        ASSERT_EQ(sqlite3_prepare_v2(db, "PRAGMA integrity_check", -1, &check, nullptr), SQLITE_OK);
        ASSERT_EQ(sqlite3_step(check), SQLITE_ROW);
        ASSERT_STREQ(reinterpret_cast<const char *>(sqlite3_column_text(check, 0)), "ok");
        sqlite3_finalize(check);
        sqlite3_close(db);
        const auto flag = clean(name);
        ASSERT_TRUE(flag == 0 || flag == 1) << flag;
        ++set[flag];
        work(
            [&](Job &job)
            {
                const auto store = open(name, Role::reader, job);
                ASSERT_TRUE(store);
                TitleQuery shows;
                shows.kind = Kind::series;
                ASSERT_EQ(all_titles(*store, job, shows, 500), sorted_ids(shows_));
                const auto ids = all_titles(*store, job, {}, 500);
                ASSERT_TRUE(std::find(films.begin(), films.end(), ids) != films.end());
            });
    }
};

// The store's file is synced first, so all it vouches for is on the drive; then one bit of one page
// changes, and the counters in page 1. Nothing is added, moved, freed or left unsynced.
TEST_F(SourceStoreMark, ChangesOneBitAndTheCounterOfASyncedFile)
{
    for (const auto &way : ways())
        for (const auto room : {Room::enough, Room::none, Room::no_journal})
        {
            SCOPED_TRACE(std::string(way.name) + kRooms[static_cast<int>(room)]);
            Files before;
            std::vector<io_vfs::Event> log;
            record(way, &before, &log, room);
            EXPECT_EQ(clean(path), 1);
            const auto mark = log.begin() + static_cast<std::ptrdiff_t>(mark_in(log));
            std::string kinds, journal;
            for (auto event = mark; event != log.end(); ++event)
                (event->file == path ? kinds : journal) += event->kind;
            ASSERT_EQ(kinds, "swws");
            // Under a journal that is synced first, if there is room.
            const bool in_place =
                room != Room::enough || std::string(way.name).ends_with("no room");
            EXPECT_EQ(journal.find('s') == std::string::npos, in_place) << journal;
            const auto written = std::find_if(mark, log.end(), [&](const auto &event)
                                              { return event.file == path && event.kind == 'w'; });
            if (!in_place)
                EXPECT_TRUE(std::any_of(mark, written, [&](const auto &event)
                                        { return event.file != path && event.kind == 's'; }));
            Drive drive(before);
            for (auto event = log.begin(); event != mark; ++event)
                drive.add(*event);
            drive.add(*mark);
            EXPECT_EQ(drive.open(path), 0u);

            // The file as it was before the mark: all else put on it.
            Files files = before;
            for (auto event = log.begin(); event != mark; ++event)
                if (event->file == path && event->kind == 'w')
                {
                    auto &file = files[path];
                    const auto at = static_cast<std::size_t>(event->at);
                    file.resize(std::max(file.size(), at + event->data.size()));
                    file.replace(at, event->data.size(), event->data);
                }
                else if (event->file == path && event->kind == 't')
                    files[path].resize(static_cast<std::size_t>(event->at));
            const auto was = files[path], now = files_now()[path];
            ASSERT_EQ(was.size(), now.size());
            std::set<std::size_t> pages;
            for (auto event = mark + 1; event != log.end(); ++event)
            {
                if (event->file != path || event->kind != 'w')
                    continue;
                EXPECT_EQ(event->data.size(), 8192u);
                EXPECT_EQ(event->at % 8192, 0);
                pages.insert(static_cast<std::size_t>(event->at));
            }
            EXPECT_EQ(pages.size(), 2u);
            EXPECT_TRUE(pages.contains(0));
            std::vector<std::size_t> others;
            for (std::size_t at = 0; at < was.size(); ++at)
                if (was[at] != now[at] && !(at >= 24 && at < 28) && !(at >= 92 && at < 100))
                    others.push_back(at);
            ASSERT_EQ(others.size(), 1u);
            EXPECT_EQ(others[0] / 8192 * 8192, *pages.rbegin());
            EXPECT_EQ(was[others[0]] ^ now[others[0]], 1);
            EXPECT_NE(was.substr(24, 4), now.substr(24, 4)); // by it others drop what they hold
        }
}

TEST_F(SourceStoreMark, ACutAnywhereInItLeavesAWholeFile)
{
    for (const auto &way : ways())
        for (const auto room : {Room::enough, Room::none})
        {
            SCOPED_TRACE(std::string(way.name) + kRooms[static_cast<int>(room)]);
            Files before;
            std::vector<io_vfs::Event> log;
            record(way, &before, &log, room);
            ASSERT_GE(log.size(), 4u);
            Drive drive(before);
            unsigned set[2] = {};
            for (std::size_t i = 0; i < log.size(); ++i)
            {
                drive.add(log[i]);
                if (i + 1 >= mark_in(log)) // from just before it on
                    drive.each_cut([&](const Files &left) { look(left, {sorted_ids(old_)}, set); });
                if (HasFatalFailure())
                    return;
            }
            EXPECT_GT(set[0], 0u);
            EXPECT_GT(set[1], 0u);
            std::printf("%s%s: %u cuts, %u marked\n", way.name, kRooms[static_cast<int>(room)],
                        set[0] + set[1], set[1]);
        }
}

// A flip marks the file in its own transaction, under the journal.
TEST_F(SourceStoreMark, ACutAnywhereInAFlipLeavesOneWholeList)
{
    const Way flip{"a flip", [this](Job &job, const auto &from_here)
                   {
                       const auto store = open(path, Role::writer, job);
                       const auto writer = store->write(Kind::movies, 2000, job);
                       ASSERT_TRUE(writer && stage(*writer, new_) && order(*writer));
                       from_here();
                       ASSERT_TRUE(writer->flip());
                   }};
    Files before;
    std::vector<io_vfs::Event> log;
    record(flip, &before, &log);
    ASSERT_FALSE(log.empty());
    EXPECT_EQ(log.front().file, path + "-journal");
    EXPECT_EQ(log.back().kind, 'd');
    Drive drive(before);
    unsigned set[2] = {};
    for (const auto &event : log)
    {
        drive.add(event);
        drive.each_cut([&](const Files &left)
                       { look(left, {sorted_ids(old_), sorted_ids(new_)}, set); });
        if (HasFatalFailure())
            return;
    }
    EXPECT_GT(set[0], 0u);
    EXPECT_GT(set[1], 0u);
    std::printf("a flip: %u cuts, %u marked\n", set[0] + set[1], set[1]);
}

// The drive failing at each step of it: the file is whole, and later saves keep their journal.
TEST_F(SourceStoreMark, AnErrorInItLeavesAWholeFileAndAJournal)
{
    for (std::uint64_t i = 0; i < 80; ++i)
    {
        SCOPED_TRACE(i);
        const auto step = i / 4; // the first is the sync before it
        const auto room = i % 4 < 2 ? Room::enough : Room::none;
        fs::remove(path);
        first_list(shows_, Kind::series);
        first_list(old_);
        std::vector<io_vfs::Event> log;
        Files left;
        work(
            [&](Job &job)
            {
                const io_vfs::Scope io;
                const auto store = open(path, Role::writer, job);
                auto writer = store->write(Kind::movies, 2000, job);
                ASSERT_TRUE(writer && stage(*writer, new_) && order(*writer));
                io_vfs::fail_from = io_vfs::counts.writes + io_vfs::counts.syncs + 1 + step;
                io_vfs::fail_once = i % 2 != 0;
                at_the_mark(room);
                writer.reset();
                io_vfs::fail_from = 0;
                io_vfs::before_sync = nullptr;
                io_vfs::full = false;
                left = files_now();
                io_vfs::log = &log;
                const bool saved = save(*store, job, Kind::movies, new_);
                io_vfs::log = nullptr;
                EXPECT_TRUE(saved);
            });
        unsigned set[2] = {};
        look(left, {sorted_ids(old_)}, set);
        if (step == 0) // not marked over what may not be synced
            EXPECT_EQ(set[0], 1u);
        ASSERT_FALSE(log.empty());
        EXPECT_EQ(log.front().file, path + "-journal");
        EXPECT_EQ(films(path), sorted_ids(new_));
    }
}

// Readers beside it: one in a transaction keeps it out, none sees it half done, and one that held
// pages from before reads them anew.
TEST_F(SourceStoreMark, ReadersBesideItSeeAllOrNothing)
{
    for (const auto room : {Room::enough, Room::none})
    {
        fs::remove(path);
        first_list(shows_, Kind::series);
        first_list(old_);
        const io_vfs::Scope io;
        work(
            [&](Job &job)
            {
                const auto store = open(path, Role::writer, job);
                const auto reader = open(path, Role::reader, job);
                ASSERT_TRUE(store && reader);
                sqlite3 *raw = nullptr;
                ASSERT_EQ(sqlite3_open(path.c_str(), &raw), SQLITE_OK);
                const auto run = [&](const char *sql)
                { return sqlite3_exec(raw, sql, nullptr, nullptr, nullptr); };
                const auto ask = [&](const char *sql)
                {
                    sqlite3_stmt *query = nullptr;
                    std::int64_t value = -1; // refused
                    if (sqlite3_prepare_v2(raw, sql, -1, &query, nullptr) == SQLITE_OK &&
                        sqlite3_step(query) == SQLITE_ROW)
                        value = sqlite3_column_int64(query, 0);
                    sqlite3_finalize(query);
                    return value;
                };
                constexpr const char *kFlag = "SELECT value FROM meta WHERE key='clean'";
                constexpr const char *kRows = "SELECT count(*) FROM title";
                const auto unfinished = [&]
                {
                    auto writer = store->write(Kind::movies, 2000, job);
                    EXPECT_TRUE(writer && stage(*writer, new_) && order(*writer));
                    return writer;
                };
                auto writer = unfinished();
                const auto rows = ask(kRows);
                ASSERT_EQ(run("BEGIN"), SQLITE_OK);
                EXPECT_EQ(ask(kFlag), 0);
                static std::string slow;
                const auto log = ptv::diag::set_log([](const char *line) { slow += line; });
                writer.reset(); // it can't be marked under this reader
                ptv::diag::set_log(log);
                EXPECT_NE(slow.find("SourceStore::abandon"), std::string::npos)
                    << slow; // it waited
                EXPECT_EQ(ask(kFlag), 0);
                EXPECT_EQ(ask(kRows), rows);
                EXPECT_EQ(all_titles(*reader, job), sorted_ids(old_));
                ASSERT_EQ(run("COMMIT"), SQLITE_OK);
                EXPECT_EQ(ask(kFlag), 0);

                writer = unfinished();
                EXPECT_EQ(all_titles(*reader, job), sorted_ids(old_)); // it holds pages now
                EXPECT_EQ(ask(kFlag), 0);
                const auto version = ask("PRAGMA data_version"), many = ask(kRows);
                unsigned writes = 0;
                at_the_mark(room);
                io_vfs::before_write = [&](const std::string &file)
                {
                    if (file != path)
                        return;
                    ++writes;
                    EXPECT_EQ(ask(kFlag), -1);
                    EXPECT_EQ(reader->titles(job, {}).state, Read::busy);
                };
                writer.reset();
                io_vfs::before_write = nullptr;
                EXPECT_EQ(writes, 2u);
                EXPECT_EQ(ask(kFlag), 1);
                EXPECT_NE(ask("PRAGMA data_version"), version);
                EXPECT_EQ(ask(kRows), many);
                EXPECT_EQ(all_titles(*reader, job), sorted_ids(old_));
                sqlite3_close(raw);
            });
    }
}

// ---- damage met after the file was opened, and drives that fail ----

class SourceStoreDamage : public SourceStoreTest
{
  protected:
    const std::vector<Title> rows_ = numbered("film", 3000);
    void SetUp() override
    {
        SourceStoreTest::SetUp();
        first_list(rows_);
        ASSERT_EQ(clean(path), 1);
    }
    static Read read_all(const SourceStore &store, Job &job)
    {
        Key after;
        for (;;)
        {
            const auto page = store.titles(job, {}, after, 500);
            if (page.state != Read::ok || !page.more)
                return page.state;
            after = page.next;
        }
    }
    // The page of `table` that holds its rows in the middle, or its last ones; overwritten.
    static void damage_leaf(const std::string &file, const std::string &table, bool last = false)
    {
        const auto root = "SELECT rootpage FROM sqlite_master WHERE name='" + table + "'";
        auto page = number(file, root.c_str());
        std::fstream bytes(file, std::ios::in | std::ios::out | std::ios::binary);
        std::string at(8192, '\0');
        const auto big = [&](std::size_t from, int count)
        {
            std::int64_t value = 0;
            for (int i = 0; i < count; ++i)
                value =
                    value << 8 | static_cast<unsigned char>(at[from + static_cast<std::size_t>(i)]);
            return value;
        };
        for (;;)
        {
            bytes.seekg((page - 1) * 8192);
            ASSERT_TRUE(bytes.read(at.data(), 8192));
            if (at[0] != 2) // no page of a WITHOUT ROWID table that has others under it
                break;
            const auto cells = static_cast<std::size_t>(big(3, 2));
            page = last ? big(8, 4) : big(static_cast<std::size_t>(big(12 + cells / 2 * 2, 2)), 4);
        }
        ASSERT_EQ(at[0], 10);
        bytes.seekp((page - 1) * 8192);
        bytes << std::string(8192, '\x5a');
    }
    // A writer's open sets the file aside; then all is as with a new one.
    void mended(Job &job)
    {
        const auto store = open(path, Role::writer, job);
        ASSERT_TRUE(store);
        EXPECT_TRUE(fs::exists(path + ".bad"));
        ASSERT_TRUE(save(*store, job, Kind::movies, rows_));
        EXPECT_EQ(all_titles(*store, job, {}, 500), sorted_ids(rows_));
        EXPECT_TRUE(store->prune(job));
        EXPECT_EQ(clean(path), 1);
        EXPECT_EQ(read_all(*open(path, Role::reader, job), job), Read::ok);
    }
};

TEST_F(SourceStoreDamage, MetByAPage)
{
    damage_leaf(path, "title");
    const auto restarted = crash_copy(); // no memory of the first has it
    work(
        [&](Job &job)
        {
            const auto reader = open(path, Role::reader, job),
                       other = open(path, Role::reader, job);
            ASSERT_TRUE(reader && other);
            EXPECT_EQ(other->titles(job, {}).state, Read::ok); // its page is whole
            const auto before = files_bytes();
            EXPECT_EQ(read_all(*reader, job), Read::failed);
            EXPECT_EQ(reader->titles(job, {}).state, Read::failed);
            EXPECT_EQ(other->titles(job, {}).state, Read::failed);
            EXPECT_EQ(opening(path, Role::reader, job), Opened::damaged);
            EXPECT_EQ(files_bytes(), before); // a reader writes nothing
            EXPECT_FALSE(fs::exists(path + ".bad"));
            mended(job);
            EXPECT_EQ(read_all(*reader, job), Read::ok);

            path = restarted;
            EXPECT_EQ(read_all(*open(path, Role::reader, job), job), Read::failed);
            mended(job);
        });
}

// In what says how a table was made, which quick_check does not look at.
TEST_F(SourceStoreDamage, OfATablesColumns)
{
    const auto spoil = [&](const std::string &table, const std::string &column)
    {
        const auto bytes = files_bytes();
        const auto at = bytes.find(column, bytes.find("CREATE TABLE " + table + "("));
        ASSERT_NE(at, std::string::npos);
        std::fstream(path, std::ios::in | std::ios::out | std::ios::binary)
                .seekp(static_cast<std::streamoff>(at))
            << 'q';
    };
    spoil("title", "tmdb");
    work(
        [&](Job &job)
        {
            EXPECT_EQ(read_all(*open(path, Role::reader, job), job), Read::failed);
            mended(job);
            fs::remove(path + ".bad");
            spoil("meta", "value");
            EXPECT_EQ(opening(path, Role::reader, job), Opened::damaged);
            mended(job);
        });
}

TEST_F(SourceStoreDamage, MetByACursor)
{
    damage_leaf(path, "title");
    work(
        [&](Job &job)
        {
            {
                const auto reader = open(path, Role::reader, job);
                auto cursor = reader->by_norm(Kind::movies);
                std::vector<SourceStore::Cursor::Item> items;
                auto state = Read::ok;
                for (std::size_t before = 1; state == Read::ok && before != items.size();)
                {
                    before = items.size();
                    state = cursor.next(job, &items);
                }
                EXPECT_EQ(state, Read::failed);
            }
            mended(job); // with no store of it open since
        });
}

TEST_F(SourceStoreDamage, MetByASave)
{
    work(
        [&](Job &job)
        {
            auto store = open(path, Role::writer, job);
            auto writer = store->write(Kind::movies, 2000, job);
            ASSERT_TRUE(writer && stage(*writer, rows_));
            damage_leaf(path, "title", true); // the new rows go behind it
            store->rest();                    // it has read that page
            EXPECT_FALSE(order(*writer));
            EXPECT_EQ(writer->fault(), Fault::failed);
            writer.reset();
            // That writer takes no more.
            auto why = Fault::none;
            EXPECT_FALSE(store->write(Kind::series, 2000, job, {}, &why));
            EXPECT_EQ(why, Fault::doubted);
            const Details details{"x", "plot", "", "", "", true};
            EXPECT_FALSE(store->save_details(job, {&details, 1}));
            EXPECT_FALSE(store->save_episodes(job, "x", 1, {}));
            EXPECT_FALSE(store->prune(job));
            EXPECT_EQ(store->titles(job, {}).state,
                      Read::failed); // not busy: it would ask for ever
            EXPECT_EQ(clean(path), 0);
            store.reset();
            mended(job);
        });
}

// Its own read, and a reader's while it saves: neither save goes on, and the flag is taken back.
TEST_F(SourceStoreDamage, MetByAReadBesideASave)
{
    damage_leaf(path, "title");
    const auto copy = crash_copy();
    work(
        [&](Job &job)
        {
            {
                const auto store = open(path, Role::writer, job);
                EXPECT_EQ(read_all(*store, job), Read::failed);
                EXPECT_EQ(clean(path), 0); // it outlasts the app
                EXPECT_FALSE(store->write(Kind::series, 2000, job));
            }
            mended(job);
            path = copy;
            {
                const auto store = open(path, Role::writer, job);
                const auto reader = open(path, Role::reader, job);
                const auto writer = store->write(Kind::series, 2000, job);
                ASSERT_TRUE(writer && stage(*writer, rows_));
                EXPECT_EQ(read_all(*reader, job), Read::failed);
                EXPECT_FALSE(order(*writer));
                EXPECT_EQ(writer->fault(), Fault::doubted);
            }
            EXPECT_EQ(clean(path), 0);
            mended(job);
        });
}

// A caller can tell a store to open again from one to leave alone.
TEST_F(SourceStoreDamage, AWriteSaysWhetherToOpenAgain)
{
    damage_leaf(path, "title");
    work(
        [&](Job &job)
        {
            auto why = Fault::none;
            {
                const auto store = open(path, Role::writer, job);
                const auto reader = open(path, Role::reader, job);
                ASSERT_TRUE(store && reader);
                {
                    const auto other = store->write(Kind::series, 2000, job);
                    ASSERT_TRUE(other);
                    EXPECT_FALSE(store->write(Kind::movies, 2000, job, {}, &why));
                    EXPECT_EQ(why, Fault::failed);
                    EXPECT_EQ(read_all(*reader, job), Read::failed);
                    EXPECT_FALSE(store->write(Kind::movies, 2000, job, {}, &why));
                    EXPECT_EQ(why, Fault::failed); // opening again is no way past the other
                    EXPECT_FALSE(stage(*other, rows_));
                    EXPECT_EQ(other->fault(), Fault::doubted);
                }
                EXPECT_FALSE(store->write(Kind::movies, 2000, job, {}, &why));
                EXPECT_EQ(why, Fault::doubted);
                EXPECT_FALSE(reader->write(Kind::movies, 2000, job, {}, &why));
                EXPECT_EQ(why, Fault::failed);
            }
            const auto store = open(path, Role::writer, job);
            ASSERT_TRUE(store);
            EXPECT_TRUE(save(*store, job, Kind::movies, rows_));
        });
}

// Damage where a save sorts says nothing of the store's file.
TEST_F(SourceStoreDamage, OfTheSortFileIsNotTheStores)
{
    work(
        [&](Job &job)
        {
            {
                const auto store = open(path, Role::writer, job);
                const auto writer = store->write(Kind::movies, 2000, job);
                ASSERT_TRUE(writer && stage(*writer, numbered("new", 60000)));
                const auto size = fs::file_size(path + ".sort");
                std::fstream sort(path + ".sort", std::ios::in | std::ios::out | std::ios::binary);
                sort.seekp(8192);
                sort << std::string(size - 8192, '\x5a');
                sort.close();
                EXPECT_FALSE(order(*writer));
                EXPECT_EQ(writer->fault(), Fault::failed);
                EXPECT_EQ(read_all(*store, job), Read::ok);
            }
            EXPECT_TRUE(open(path, Role::writer, job));
            EXPECT_FALSE(fs::exists(path + ".bad"));
            EXPECT_EQ(read_all(*open(path, Role::reader, job), job), Read::ok);
        });
}

// Details, episodes and a prune when a sync fails, once or from then on: the file is checked by the
// next to open it, once.
TEST_F(SourceStoreDamage, ADriveThatFailsUnderAnyWriteLeavesAFileToCheck)
{
    const Details details{"x", "plot", "", "", "", true};
    const EpisodeRow episode{1, 1, "e", "name", "", "", ""};
    const std::vector<std::pair<const char *, std::function<bool(SourceStore &, Job &)>>> changes =
        {{"details",
          [&](auto &store, auto &job) { return store.save_details(job, {&details, 1}); }},
         {"episodes",
          [&](auto &store, auto &job) { return store.save_episodes(job, "x", 1, {&episode, 1}); }},
         {"prune", [&](auto &store, auto &job) { return store.prune(job); }}};
    const auto good = crash_copy();
    for (const auto &[name, run] : changes)
        for (const bool once : {true, false})
        {
            unsigned failed = 0;
            for (std::uint64_t more = 1; more <= 60; ++more)
            {
                SCOPED_TRACE(std::string(name) + (once ? " once " : " on ") + std::to_string(more));
                fs::copy_file(good, path, fs::copy_options::overwrite_existing);
                bool ok = false, sync = false;
                work(
                    [&](Job &job)
                    {
                        const io_vfs::Scope io;
                        const auto store = open(path, Role::writer, job);
                        ASSERT_TRUE(store);
                        io_vfs::fail_once = once;
                        io_vfs::fail_from = io_vfs::counts.writes + io_vfs::counts.syncs + more;
                        ok = run(*store, job);
                        sync = io_vfs::sync_failed;
                    });
                if (ok)
                    break;
                if (sync && once)
                    EXPECT_EQ(clean(path), 0);
                failed += sync;
                const Traced traced;
                for (int i = 0; i < 2; ++i)
                    work([&](Job &job) { EXPECT_TRUE(open(path, Role::writer, job)); });
                // A prune ends in a mark: a drive that stays broken fails its sync too.
                const bool mark = !once && std::string(name) == "prune";
                EXPECT_EQ(Traced::running("quick_check"), sync || mark ? 1u : 0u);
                EXPECT_EQ(films(path), sorted_ids(rows_));
            }
            EXPECT_GT(failed, 1u) << name;
        }
}

// A cut between a vacuum's commit and its truncate leaves pages past the end the header gives. Only
// the writer cuts them off, with no reader's connection open, and until then the file is not clean.
TEST_F(SourceStoreDamage, AFileLongerThanItSaysIsNotMarkedClean)
{
    const auto size = fs::file_size(path), longer = size + 3 * 8192;
    static std::string logged;
    logged.clear();
    const auto log = ptv::diag::set_log([](const char *line) { logged += line; });
    work(
        [&](Job &job)
        {
            const io_vfs::Scope io;
            const auto writer_leaves = [&](std::uintmax_t bytes, std::int64_t flag)
            {
                EXPECT_TRUE(open(path, Role::writer, job));
                EXPECT_EQ(fs::file_size(path), bytes);
                EXPECT_EQ(clean(path), flag);
            };
            auto reader = open(path, Role::reader, job);
            ASSERT_TRUE(reader);
            EXPECT_EQ(read_all(*reader, job), Read::ok); // its connection stays open
            change(path, "UPDATE meta SET value=0 WHERE key='clean'");
            std::ofstream(path, std::ios::binary | std::ios::app) << std::string(3 * 8192, '\x5a');
            writer_leaves(longer, 0);
            EXPECT_EQ(read_all(*reader, job), Read::ok);
            reader.reset();

            EXPECT_TRUE(open(path, Role::reader, job));
            EXPECT_EQ(fs::file_size(path), longer);
            EXPECT_EQ(clean(path), 0);

            io_vfs::no_truncate = true;
            writer_leaves(longer, 0);
            io_vfs::no_truncate = false;
            logged.clear();
            const Traced traced;
            writer_leaves(size, 1);
            writer_leaves(size, 1);
            EXPECT_EQ(Traced::running("quick_check"), 1u);
        });
    ptv::diag::set_log(log);
    EXPECT_NE(logged.find("from " + std::to_string(longer) + " to " + std::to_string(size)),
              std::string::npos)
        << logged;
    EXPECT_EQ(films(path), sorted_ids(rows_));
}

// The header gives too few pages, but SQLite goes by the file's size: none is cut off.
TEST_F(SourceStoreDamage, AFileIsNotCutByACountThatIsNotValid)
{
    change(path, "UPDATE meta SET value=0 WHERE key='clean'");
    auto bytes = files_bytes();
    ASSERT_EQ(bytes.substr(24, 4), bytes.substr(92, 4));
    bytes[95] = static_cast<char>(bytes[95] + 1); // valid for another state
    bytes.replace(28, 4, std::string("\0\0\0\5", 4));
    std::ofstream(path, std::ios::binary) << bytes;
    const Traced traced;
    work([&](Job &job) { EXPECT_TRUE(open(path, Role::writer, job)); });
    EXPECT_EQ(Traced::running("BEGIN EXCLUSIVE"), 0u); // nor is it tried
    EXPECT_EQ(fs::file_size(path), bytes.size());
    EXPECT_EQ(films(path), sorted_ids(rows_));
}

// A journal may hold pages past the end the header gives: neither cut nor marked beside one.
TEST_F(SourceStoreDamage, AFileIsNotCutBesideAJournal)
{
    change(path, "UPDATE meta SET value=0 WHERE key='clean'");
    const auto size = fs::file_size(path) + 3 * 8192;
    std::ofstream(path, std::ios::binary | std::ios::app) << std::string(3 * 8192, '\x5a');
    // Not a hot one, or SQLite would play it back and delete it first.
    std::ofstream(path + "-journal", std::ios::binary) << std::string(512, '\0');
    work([&](Job &job) { EXPECT_TRUE(open(path, Role::writer, job)); });
    EXPECT_EQ(fs::file_size(path), size);
    EXPECT_EQ(clean(path), 0);
    EXPECT_EQ(films(path), sorted_ids(rows_));
}

// A store of a newer build, whose tables this one can't use or even read, is not a damaged one.
TEST_F(SourceStoreDamage, ANewerLayoutIsNotDamage)
{
    const auto newer = [&](bool readable)
    {
        fs::remove(path);
        first_list(rows_);
        change(path, "PRAGMA user_version=3");
        if (!readable)
            change(path, "PRAGMA writable_schema=1;"
                         "UPDATE sqlite_master SET sql='CREATE TABLE title(?' "
                         "WHERE name='title'");
    };
    static std::vector<std::string> logged;
    const auto log = ptv::diag::set_log([](const char *line) { logged.emplace_back(line); });
    for (const bool readable : {true, false})
    {
        SCOPED_TRACE(readable);
        newer(readable);
        const auto before = files_bytes();
        logged.clear();
        work(
            [&](Job &job)
            {
                const auto beside = files();
                for (const int age : {0, 3600}) // the later ones from memory
                {
                    fs::last_write_time(path, fs::file_time_type::clock::now() -
                                                  std::chrono::seconds(age));
                    for (int i = 0; i < 3; ++i)
                        EXPECT_EQ(opening(path, Role::reader, job), Opened::none);
                }
                EXPECT_EQ(files_bytes(), before);
                EXPECT_EQ(files(), beside);
                const auto lines = [&] {
                    return std::count(logged.begin(), logged.end(),
                                      "source store: layout 3 replaced by 2");
                };
                EXPECT_EQ(lines(), 0);
                for (int i = 0; i < 2; ++i)
                {
                    const auto store = open(path, Role::writer, job);
                    ASSERT_TRUE(store);
                    EXPECT_TRUE(save(*store, job, Kind::movies, rows_));
                    EXPECT_EQ(lines(), 1);
                }
            });
        EXPECT_FALSE(fs::exists(path + ".bad"));
        EXPECT_EQ(films(path), sorted_ids(rows_));
    }
    logged.clear(); // another source's is replaced too, of the same layout
    work([&](Job &job) { EXPECT_TRUE(open(path, Role::writer, job, kSource + 1)); });
    for (const auto &line : logged)
        EXPECT_EQ(line.find("layout"), std::string::npos) << line;
    ptv::diag::set_log(log);
}

// SQLite can't use either (a schema format there is not): only one known to be a store is set
// aside. The other is replaced, as one whose id alone is damaged.
TEST_F(SourceStoreDamage, AnErrorInAFileThatIsNoStoreIsNotDamage)
{
    for (const bool store : {false, true})
    {
        SCOPED_TRACE(store);
        if (!store)
            change(path, "PRAGMA application_id=7");
        else
        {
            fs::remove(path);
            first_list(rows_);
        }
        auto bytes = files_bytes();
        bytes[47] = 9;
        std::ofstream(path, std::ios::binary) << bytes;
        work(
            [&](Job &job)
            {
                for (int i = 0; i < 2; ++i)
                    EXPECT_EQ(opening(path, Role::reader, job),
                              store ? Opened::damaged : Opened::none);
                EXPECT_EQ(files_bytes(), bytes);
                // Not known to be either while its header can't be read.
                const auto copy = crash_copy();
                const io_vfs::Scope io;
                (void)opening(copy, Role::reader, job);
                const auto reads = io_vfs::counts.reads;
                ASSERT_GT(reads, 3u);
                // A writer does not look at the file first, which takes two; the last it makes of
                // this one is of the header.
                for (const auto role : {Role::reader, Role::writer})
                    for (std::uint64_t from = 1; from <= reads - (role == Role::writer ? 2 : 0);
                         ++from)
                    {
                        io_vfs::fail_read_from = io_vfs::counts.reads + from;
                        EXPECT_EQ(opening(copy, role, job), Opened::unreadable) << from;
                        EXPECT_EQ(fs::file_size(copy), bytes.size()) << from;
                    }
                io_vfs::fail_read_from = 0;
                const auto writer = open(path, Role::writer, job);
                ASSERT_TRUE(writer);
                EXPECT_TRUE(save(*writer, job, Kind::movies, rows_));
            });
        EXPECT_EQ(fs::exists(path + ".bad"), store);
        EXPECT_EQ(films(path), sorted_ids(rows_));
    }
}

// Whichever read fails, or however little memory there is, a whole file stays where it is.
class SourceStoreWhole : public SourceStoreDamage
{
  protected:
    std::string whole_;
    Opened why_ = Opened::unreadable; // when it isn't opened
    void SetUp() override
    {
        SourceStoreDamage::SetUp();
        work(
            [&](Job &job)
            {
                const auto store = open(path, Role::writer, job);
                ASSERT_TRUE(store);
                ASSERT_TRUE(save(*store, job, Kind::movies, rows_));
                const std::string plot(50000, 'p');
                const Details details{"x", plot, "", "", "", true};
                ASSERT_TRUE(store->save_details(job, {&details, 1}));
                ASSERT_TRUE(store->prune(job));
            });
        // quick_check reads each kind of page there is.
        ASSERT_GT(number(path, "PRAGMA freelist_count"), 2);
        change(path, "UPDATE meta SET value=0 WHERE key='clean'");
        whole_ = files_bytes();
    }
    void still_whole(Job &job, Role role, Opened result)
    {
        EXPECT_TRUE(result == Opened::ok || result == why_) << static_cast<int>(result);
        EXPECT_FALSE(fs::exists(path + ".bad"));
        const auto store = open(path, role, job);
        ASSERT_TRUE(store);
        EXPECT_EQ(read_all(*store, job), Read::ok);
        EXPECT_EQ(store->info(job, Kind::movies).rows, 3000);
    }
};
TEST_F(SourceStoreWhole, WhicheverReadFails)
{
    for (const auto role : {Role::reader, Role::writer})
        for (const bool once : {true, false})
        {
            std::uint64_t at = 1;
            for (bool failed = true; failed; ++at)
            {
                SCOPED_TRACE(std::to_string(static_cast<int>(role)) + (once ? " once " : " from ") +
                             std::to_string(at));
                std::ofstream(path, std::ios::binary) << whole_;
                work(
                    [&](Job &job)
                    {
                        auto result = Opened::ok;
                        {
                            const io_vfs::Scope io;
                            io_vfs::fail_once = once;
                            io_vfs::fail_read_from = at;
                            result = opening(path, role, job);
                            failed = io_vfs::counts.reads >= at;
                        }
                        still_whole(job, role, result);
                    });
                if (HasFailure())
                    return;
            }
            EXPECT_GT(at, 50u);
        }
}
TEST_F(SourceStoreWhole, HoweverLittleMemoryThereIs)
{
    why_ = Opened::memory;
    for (const auto role : {Role::reader, Role::writer})
    {
        unsigned failed = 0, opened = 0;
        for (int step = 0; opened < 50 && step < 2000; ++step)
        {
            SCOPED_TRACE(step);
            std::ofstream(path, std::ios::binary) << whole_;
            work(
                [&](Job &job)
                {
                    sqlite3_hard_heap_limit64(sqlite3_memory_used() + 1 + step * 3000);
                    const auto result = opening(path, role, job);
                    sqlite3_hard_heap_limit64(0);
                    ++(result == Opened::ok ? opened : failed);
                    still_whole(job, role, result);
                });
            if (HasFailure())
                break;
        }
        EXPECT_EQ(opened, 50u);
        EXPECT_GT(failed, 20u);
    }
    sqlite3_hard_heap_limit64(0);
}

// Rows where a search by key misses them, which quick_check passes: whatever goes from one to the
// next ends there, and the next writer sets the file aside, also after a restart.
class SourceStoreOrder : public SourceStoreDamage
{
  protected:
    // Runs `sql` with one column of a table's key turned round.
    static void turned(const std::string &file, const std::string &table, const std::string &key,
                       const std::string &sql)
    {
        const auto turn = [&](const std::string &from, const std::string &to)
        {
            change(file, ("PRAGMA writable_schema=1;UPDATE sqlite_master SET sql=replace(sql,'" +
                          from + "','" + to + "') WHERE name='" + table + "'")
                             .c_str());
        };
        turn("PRIMARY KEY(" + key, "PRIMARY KEY(" + key + " DESC");
        change(file, sql.c_str());
        turn("PRIMARY KEY(" + key + " DESC", "PRIMARY KEY(" + key);
    }
    static std::string passed(const std::string &file)
    {
        sqlite3 *db = nullptr;
        std::string text;
        EXPECT_EQ(sqlite3_open(file.c_str(), &db), SQLITE_OK);
        sqlite3_exec(
            db, "PRAGMA quick_check",
            [](void *to, int, char **values, char **)
            {
                static_cast<std::string *>(to)->append(values[0]);
                return 0;
            },
            &text, nullptr);
        sqlite3_close(db);
        return text;
    }
};
TEST_F(SourceStoreOrder, EndsAPrune)
{
    first_list(numbered("live", 700), Kind::live);
    for (int i = 0; i < 20; ++i)
        change(path, ("INSERT INTO cat(gen,cat) VALUES((SELECT gen FROM list WHERE name='live')," +
                      std::to_string(i) + ")")
                         .c_str());
    const auto good = files_bytes();
    const std::pair<const char *, const char *> tables[] = {
        {"channel", "gen,pos"}, {"title", "gen,rank"},   {"entry", "gen,ix,a,b,at"},
        {"word", "gen,w,last"}, {"mark", "gen,fold,id"}, {"cat", "gen,cat"}};
    const auto ends = [&](Job &job)
    {
        EXPECT_EQ(passed(path), "ok");
        {
            const auto store = open(path, Role::writer, job);
            ASSERT_TRUE(store);
            EXPECT_FALSE(store->prune(job));
            EXPECT_FALSE(store->prune(job));
        }
        EXPECT_EQ(clean(path), -1);
        const auto restarted = crash_copy(); // its path is in no doubt
        for (const auto &file : {path, restarted})
        {
            EXPECT_EQ(opening(file, Role::reader, job), Opened::damaged);
            const auto store = open(file, Role::writer, job);
            ASSERT_TRUE(store);
            EXPECT_TRUE(fs::exists(file + ".bad"));
            EXPECT_TRUE(store->prune(job));
            EXPECT_EQ(clean(file), 1);
        }
    };
    for (const auto &[table, key] : tables)
    {
        SCOPED_TRACE(table);
        fs::remove(path + ".bad");
        std::ofstream(path, std::ios::binary) << good;
        std::string values = "7";
        for (const char *c = key; *c; ++c)
            if (*c == ',')
                values += ",7";
        turned(path, table, "gen",
               std::string("INSERT INTO ") + table + "(" + key + ") VALUES(" + values + ")");
        bounded(ends);
        if (HasFailure())
            return;
    }
    // A generation that is no number comes after them all, and reads as 0.
    for (const bool all : {true, false})
    {
        SCOPED_TRACE(all);
        fs::remove(path + ".bad");
        std::ofstream(path, std::ios::binary) << good;
        change(path, "UPDATE title SET gen='x' WHERE rank=2999");
        if (!all) // a list that is not there has generation 0
            change(path, "DELETE FROM list WHERE name='live'");
        else
            change(path, "INSERT INTO list VALUES('series',9,0,0,0,0,0,0,0,NULL,NULL)");
        bounded(ends);
        if (HasFailure())
            return;
    }
}
TEST_F(SourceStoreOrder, EndsWhatAReaderGoesThrough)
{
    first_list(numbered("live", 700), Kind::live);
    const auto good = files_bytes();
    const auto of = [&](const char *sql) { return std::to_string(number(path, sql)); };
    struct Way
    {
        const char *name;
        std::function<void()> damage;
        // One step from where the last one ended.
        std::function<std::function<Read()>(const SourceStore &, Job &)> steps;
    };
    const auto pages = [](const auto &read)
    {
        return [read, after = Key{}]() mutable
        {
            const auto page = read(after);
            after = page.next;
            return page.state != Read::ok || page.more ? page.state : Read::none;
        };
    };
    const Way ways[] = {
        {"a cursor",
         [&]
         {
             change(path, "UPDATE entry SET a='x' WHERE (gen,ix,a)=(SELECT gen,ix,a FROM entry "
                          "WHERE gen=(SELECT gen FROM list WHERE name='movies') "
                          "ORDER BY ix DESC,a DESC LIMIT 1)");
         },
         [](const SourceStore &store, Job &job)
         {
             return [&job, cursor = store.by_norm(Kind::movies)]() mutable
             {
                 std::vector<SourceStore::Cursor::Item> items;
                 const auto state = cursor.next(job, &items);
                 return state == Read::ok && items.empty() ? Read::none : state;
             };
         }},
        {"a word", [&] { change(path, "UPDATE word SET last='x' WHERE w='item100000'"); },
         [&](const SourceStore &store, Job &job)
         {
             return pages([&](const Key &after)
                          { return store.search(job, "item100000", kAllKinds, after, 500); });
         }},
        {"names", [&] { change(path, "UPDATE title SET fold='a' WHERE rank=199"); },
         [&](const SourceStore &store, Job &job)
         { return pages([&](const Key &after) { return store.titles(job, {}, after, 100); }); }},
        {"newest", [&] { change(path, "UPDATE title SET fold='a' WHERE rank=199"); },
         [&](const SourceStore &store, Job &job)
         {
             return pages(
                 [&](const Key &after)
                 {
                     TitleQuery query;
                     query.cat = 0;
                     query.newest = true;
                     return store.titles(job, query, after, 100);
                 });
         }},
        {"names of channels", [&] { change(path, "UPDATE channel SET fold='a'"); },
         [&](const SourceStore &store, Job &job)
         {
             return pages(
                 [&](const Key &after)
                 {
                     ChannelQuery query;
                     query.by_name = true;
                     return store.channels(job, query, after, 100);
                 });
         }},
        {"matches", [&] { change(path, "UPDATE title SET fold='a film' WHERE rank=199"); },
         [&](const SourceStore &store, Job &job)
         {
             return pages([&](const Key &after)
                          { return store.search(job, "film", kAllKinds, after, 100); });
         }},
        {"the provider's order",
         [&]
         {
             const auto gen = of("SELECT gen FROM list WHERE name='live'");
             change(path, ("DELETE FROM channel WHERE pos=0 AND gen=" + gen).c_str());
             turned(path, "channel", "gen,pos",
                    "INSERT INTO channel(gen,pos,id) VALUES(" + gen + ",0,'x')");
         },
         [&](const SourceStore &store, Job &job)
         { return pages([&](const Key &after) { return store.channels(job, {}, after, 100); }); }},
    };
    for (const auto &way : ways)
    {
        SCOPED_TRACE(way.name);
        fs::remove(path + ".bad");
        std::ofstream(path, std::ios::binary) << good;
        way.damage();
        EXPECT_EQ(passed(path), "ok");
        bounded(
            [&](Job &job)
            {
                {
                    const auto store = open(path, Role::reader, job);
                    ASSERT_TRUE(store);
                    const auto step = way.steps(*store, job);
                    auto state = Read::ok;
                    for (int steps = 0; steps < 100 && state == Read::ok; ++steps)
                        state = step();
                    EXPECT_EQ(state, Read::failed);
                }
                EXPECT_EQ(opening(path, Role::reader, job), Opened::damaged);
                mended(job);
            });
        if (HasFailure())
            return;
    }
}

// Another process may be reading the pages: only a lock of the whole file lets them be cut off.
TEST_F(SourceStoreDamage, AFileSomeoneElseReadsIsNotCut)
{
    change(path, "UPDATE meta SET value=0 WHERE key='clean'");
    const auto size = fs::file_size(path);
    std::ofstream(path, std::ios::binary | std::ios::app) << std::string(3 * 8192, '\x5a');
    sqlite3 *other = nullptr;
    ASSERT_EQ(sqlite3_open(path.c_str(), &other), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(other, "BEGIN;SELECT * FROM meta", nullptr, nullptr, nullptr),
              SQLITE_OK);
    {
        const Sleepless clock;
        work([&](Job &job) { EXPECT_TRUE(open(path, Role::writer, job)); });
    }
    EXPECT_EQ(fs::file_size(path), size + 3 * 8192);
    sqlite3_close(other);
    EXPECT_EQ(clean(path), 0);
    work([&](Job &job) { EXPECT_TRUE(open(path, Role::writer, job)); });
    EXPECT_EQ(fs::file_size(path), size);
}

// To open and close the file would drop every lock this process has on it.
TEST_F(SourceStoreDamage, LookingForTheFileKeepsItsLocks)
{
    // Asked from another process: /proc/locks repeats and skips lines while others lock files.
    const auto locked = [&]
    {
        const pid_t child = fork();
        if (child == 0)
        {
            struct flock lock = {};
            lock.l_type = F_WRLCK;
            const int file = ::open(path.c_str(), O_RDWR);
            const bool asked = file >= 0 && fcntl(file, F_GETLK, &lock) == 0;
            _exit(!asked ? 2 : lock.l_type != F_UNLCK && lock.l_pid == getppid() ? 1 : 0);
        }
        int status = 0;
        EXPECT_EQ(waitpid(child, &status, 0), child);
        return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    };
    ASSERT_EQ(locked(), 0);
    sqlite3 *other = nullptr;
    ASSERT_EQ(sqlite3_open(path.c_str(), &other), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(other, "BEGIN;SELECT * FROM meta", nullptr, nullptr, nullptr),
              SQLITE_OK);
    ASSERT_EQ(locked(), 1);
    for (const auto role : {Role::reader, Role::writer})
    {
        work([&](Job &job) { EXPECT_TRUE(open(path, role, job)); });
        EXPECT_EQ(locked(), 1);
    }
    sqlite3_close(other);
}

// The drive fails under the clean mark: only a check may call the file clean after that, also when
// it was tried again for lack of memory.
TEST_F(SourceStoreMark, ADriveThatFailsUnderItLeavesADoubt)
{
    for (const bool memory_first : {false, true})
    {
        SCOPED_TRACE(memory_first);
        fs::remove(path);
        first_list(old_);
        const Traced traced;
        work(
            [&](Job &job)
            {
                const io_vfs::Scope io;
                const auto store = open(path, Role::writer, job);
                ASSERT_TRUE(store);
                unsigned syncs = 0; // of the file: the first is before the mark
                {
                    const auto writer = store->write(Kind::movies, 2000, job);
                    ASSERT_TRUE(writer && stage(*writer, new_));
                    io_vfs::before_sync = [&](const std::string &file)
                    {
                        if (file != path || ++syncs > 1u + memory_first)
                            return;
                        io_vfs::fail_once = true;
                        io_vfs::fail_with =
                            memory_first && syncs == 1 ? SQLITE_IOERR_NOMEM : SQLITE_IOERR_FSYNC;
                        io_vfs::fail_from = io_vfs::counts.writes + io_vfs::counts.syncs + 1;
                    };
                }
                EXPECT_TRUE(io_vfs::sync_failed);
                io_vfs::fail_from = 0;
                io_vfs::before_sync = nullptr;
                EXPECT_EQ(clean(path), 0);
                EXPECT_TRUE(store->prune(job));
                EXPECT_EQ(clean(path), 0);
                EXPECT_TRUE(save(*store, job, Kind::movies, new_));
                EXPECT_EQ(clean(path), 0);
            });
        EXPECT_EQ(Traced::running("quick_check"), 0u);
        EXPECT_EQ(films(path), sorted_ids(new_));
        EXPECT_EQ(Traced::running("quick_check"), 1u);
        EXPECT_EQ(clean(path), 1);
    }
}

// The same under the mark that follows an open's check.
TEST_F(SourceStoreMark, ADriveThatFailsUnderAnOpensMarkLeavesADoubt)
{
    first_list(old_);
    change(path, "UPDATE meta SET value=0 WHERE key='clean'");
    const Traced traced;
    work(
        [&](Job &job)
        {
            const io_vfs::Scope io;
            io_vfs::fail_from = 1;
            io_vfs::fail_once = true;
            const auto store = open(path, Role::writer, job);
            ASSERT_TRUE(store);
            EXPECT_TRUE(io_vfs::sync_failed);
            io_vfs::fail_from = 0;
            EXPECT_TRUE(store->prune(job));
            EXPECT_EQ(clean(path), 0);
        });
    EXPECT_EQ(Traced::running("quick_check"), 1u);
    EXPECT_EQ(films(path), sorted_ids(old_));
    EXPECT_EQ(Traced::running("quick_check"), 2u);
    EXPECT_EQ(clean(path), 1);
}

// The journal could be made, and its sync failed: that is no reason to do without one.
TEST_F(SourceStoreMark, InPlaceOnlyWhereThereIsNoRoom)
{
    first_list(old_);
    change(path, "UPDATE meta SET value=0 WHERE key='clean'");
    const Traced traced;
    work(
        [&](Job &job)
        {
            const io_vfs::Scope io;
            io_vfs::fail_once = true;
            io_vfs::before_sync = [](const std::string &file)
            {
                if (file.ends_with("-journal") && io_vfs::fail_from == 0)
                    io_vfs::fail_from = io_vfs::counts.writes + io_vfs::counts.syncs + 1;
            };
            EXPECT_TRUE(open(path, Role::writer, job));
            EXPECT_TRUE(io_vfs::sync_failed);
        });
    EXPECT_EQ(Traced::running("journal_mode=MEMORY"), 0u);
    EXPECT_EQ(clean(path), 0);
}

// An error in one of ours would read as damage and set whole files aside.
TEST_F(SourceStoreTest, EveryStatementCompilesOnAFreshFile)
{
    work([&](Job &job) { ASSERT_TRUE(open(path, Role::writer, job)); });
    ASSERT_TRUE(fs::exists(path));
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open(path.c_str(), &db), SQLITE_OK);
    for (const char *sql : SourceStore::statements())
    {
        sqlite3_stmt *statement = nullptr;
        EXPECT_EQ(sqlite3_prepare_v2(db, sql, -1, &statement, nullptr), SQLITE_OK)
            << "WHOLE FILES WOULD BE SET ASIDE: " << sql << ": " << sqlite3_errmsg(db);
        sqlite3_finalize(statement);
    }
    sqlite3_close(db);
}

// A damaged file without its journal could pass for a whole one.
TEST_F(SourceStoreDamage, RemoveKeepsTheJournalOfAFileItCannotDelete)
{
    fs::remove(path);
    fs::create_directory(path);
    std::ofstream(path + "/kept") << "x";
    std::ofstream(path + "-journal") << "x";
    work([&](Job &job) { EXPECT_FALSE(SourceStore::remove(path, job)); });
    EXPECT_TRUE(fs::exists(path + "-journal"));
}

bool g_deny = false;
int no_way_back(sqlite3 *db, char **, const sqlite3_api_routines *)
{
    return sqlite3_set_authorizer(
        db,
        [](void *, int action, const char *name, const char *value, const char *, const char *)
        {
            const bool back = action == SQLITE_PRAGMA && std::string(name) == "journal_mode" &&
                              value && std::string(value) == "DELETE";
            return g_deny && back ? SQLITE_DENY : SQLITE_OK;
        },
        nullptr);
}
// Marked in place, and SQLite won't go back to a journal on the drive: nothing more is written.
TEST_F(SourceStoreDamage, NothingIsWrittenWithoutAJournal)
{
    sqlite3_auto_extension(reinterpret_cast<void (*)()>(no_way_back));
    work(
        [&](Job &job)
        {
            const io_vfs::Scope io;
            {
                const auto store = open(path, Role::writer, job);
                auto writer = store->write(Kind::movies, 2000, job);
                ASSERT_TRUE(writer);
                io_vfs::full = g_deny = true;
                writer.reset();
                io_vfs::full = g_deny = false;
                EXPECT_EQ(clean(path), 1);
                const auto before = files_bytes();
                const Details details{"x", "plot", "", "", "", true};
                EXPECT_FALSE(store->save_details(job, {&details, 1}));
                const EpisodeRow episode{1, 1, "e", "name", "", "", ""};
                EXPECT_FALSE(store->save_episodes(job, "x", 1, {&episode, 1}));
                EXPECT_FALSE(store->prune(job));
                auto why = Fault::none; // so categories() has no Writer to be called on
                EXPECT_FALSE(store->write(Kind::movies, 2000, job, {}, &why));
                EXPECT_EQ(why, Fault::failed);
                EXPECT_EQ(files_bytes(), before);
            }
            const auto store = open(path, Role::writer, job);
            EXPECT_TRUE(save(*store, job, Kind::movies, rows_));
        });
    sqlite3_cancel_auto_extension(reinterpret_cast<void (*)()>(no_way_back));
}

// The player may leave SQLite no memory. That is no damage, and no reason to check the file.
class SourceStoreMemory : public SourceStoreTest
{
  protected:
    const std::vector<Title> old_ = numbered("old", 12), new_ = numbered("new", 14);
    std::string good_;
    void SetUp() override
    {
        SourceStoreTest::SetUp();
        first_list(old_);
        first_list(old_); // leaves a generation to prune
        good_ = files_bytes();
    }
    struct Way
    {
        const char *name;
        std::function<bool(SourceStore &, Job &)> run;
    };
    std::vector<Way> ways()
    {
        return {{"save",
                 [this](SourceStore &store, Job &job)
                 {
                     auto why = Fault::none;
                     const auto writer = store.write(Kind::movies, 2000, job, {}, &why);
                     const CategoryRow category{1, "category", 1, 0, 0};
                     if (writer && stage(*writer, new_) && writer->categories({&category, 1}) &&
                         order(*writer) && writer->flip())
                         return true;
                     EXPECT_EQ(writer ? writer->fault() : why, Fault::memory);
                     return false;
                 }},
                {"details",
                 [](SourceStore &store, Job &job)
                 {
                     const std::string plot(20000, 'p');
                     const Details details{"x", plot, "", "", "", true};
                     return store.save_details(job, {&details, 1});
                 }},
                {"episodes",
                 [](SourceStore &store, Job &job)
                 {
                     const EpisodeRow episode{1, 1, "e", "name", "", "", ""};
                     return store.save_episodes(job, "x", 1, {&episode, 1});
                 }},
                {"prune", [](SourceStore &store, Job &job) { return store.prune(job); }},
                {"read", [this](SourceStore &store, Job &job)
                 {
                     const auto page = store.titles(job, {}, {}, 500);
                     const auto search = store.search(job, "item1", kAllKinds);
                     for (const auto state : {page.state, search.state})
                         EXPECT_TRUE(state == Read::ok || state == Read::memory)
                             << static_cast<int>(state);
                     if (page.state == Read::ok)
                         EXPECT_EQ(page.rows.size(), old_.size());
                     return page.state == Read::ok && search.state == Read::ok;
                 }}};
    }
    // Runs `way` with one failure after another, as `arm` sets it up, until there is none to meet.
    void each(const Way &way, bool stays, const std::function<void(std::uint64_t)> &arm,
              const std::function<bool()> &met, const std::function<void()> &disarm)
    {
        unsigned failed = 0;
        bool more = true;
        for (std::uint64_t at = 1; more; ++at)
        {
            SCOPED_TRACE(std::string(way.name) + (stays ? " from " : " once ") +
                         std::to_string(at));
            std::ofstream(path, std::ios::binary) << good_;
            const Traced traced;
            work(
                [&](Job &job)
                {
                    auto store = open(path, Role::writer, job);
                    ASSERT_TRUE(store);
                    arm(at);
                    const bool ok = way.run(*store, job);
                    more = met();
                    disarm();
                    failed += !ok;
                    const bool saved = ok && std::string(way.name) == "save";
                    EXPECT_EQ(all_titles(*store, job), sorted_ids(saved ? new_ : old_));
                    if (stays) // then too the file was left as whole, once closed
                    {
                        store.reset();
                        EXPECT_EQ(clean(path), 1);
                        store = open(path, Role::writer, job);
                        ASSERT_TRUE(store);
                    }
                    EXPECT_EQ(clean(path), 1);
                    EXPECT_TRUE(save(*store, job, Kind::movies, new_));
                    EXPECT_EQ(all_titles(*store, job), sorted_ids(new_));
                    store.reset();
                    EXPECT_EQ(opening(path, Role::reader, job), Opened::ok);
                });
            EXPECT_EQ(Traced::running("quick_check"), 0u);
            EXPECT_EQ(clean(path), 1);
            EXPECT_FALSE(fs::exists(path + ".bad"));
            if (HasFailure())
                return;
        }
        EXPECT_GT(failed, 1u) << way.name;
    }
};
TEST_F(SourceStoreMemory, NoneAtAnyStepLeavesTheFileInNoDoubt)
{
    const io_vfs::Memory memory;
    for (const auto &way : ways())
        for (const bool stays : {false, true})
        {
            each(
                way, stays,
                [&](std::uint64_t at)
                {
                    io_vfs::Memory::once = !stays;
                    io_vfs::Memory::fail_from = io_vfs::Memory::count + at;
                },
                [] { return io_vfs::Memory::count >= io_vfs::Memory::fail_from; },
                [] { io_vfs::Memory::fail_from = 0; });
            if (HasFailure())
                return;
        }
}
// It never says there is no list, which would be fetched anew, and it holds no writer up after.
TEST_F(SourceStoreMemory, AReaderWithNoneReadsOnLater)
{
    const io_vfs::Memory memory;
    const Traced traced;
    unsigned failed = 0;
    for (const bool once : {true, false})
    {
        bool more = true;
        for (std::uint64_t at = 1; more; ++at)
        {
            SCOPED_TRACE(std::to_string(at) + (once ? " once" : " from"));
            work(
                [&](Job &job)
                {
                    const auto store = open(path, Role::reader, job);
                    ASSERT_TRUE(store);
                    io_vfs::Memory::once = once;
                    io_vfs::Memory::fail_from = io_vfs::Memory::count + at;
                    const auto state = store->titles(job, {}, {}, 500).state;
                    more = io_vfs::Memory::count >= io_vfs::Memory::fail_from;
                    io_vfs::Memory::fail_from = 0;
                    EXPECT_TRUE(state == Read::ok || state == Read::memory)
                        << static_cast<int>(state);
                    failed += state == Read::memory;
                    const auto writer = open(path, Role::writer, job);
                    ASSERT_TRUE(writer);
                    const Details details{"x", "plot", "", "", "", true};
                    EXPECT_TRUE(writer->save_details(job, {&details, 1}));
                    EXPECT_EQ(all_titles(*store, job), sorted_ids(old_));
                });
            if (HasFailure())
                return;
        }
    }
    EXPECT_GT(failed, 20u);
    EXPECT_EQ(Traced::running("quick_check"), 0u);
    EXPECT_EQ(clean(path), 1);
}
// As a rollback that failed would leave it: whatever comes next ends the transaction first, as
// SQLite refuses a pragma inside it with what else means damage.
TEST_F(SourceStoreMemory, ATransactionLeftOpenIsNoDamage)
{
    for (const auto &way : ways())
    {
        SCOPED_TRACE(way.name);
        std::ofstream(path, std::ios::binary) << good_;
        const Traced traced;
        work(
            [&](Job &job)
            {
                const auto store = open(path, Role::writer, job);
                ASSERT_TRUE(store && store->save_details(job, {}));
                sqlite3 *own = nullptr;
                {
                    const std::lock_guard lock(g_trace.mutex);
                    ASSERT_EQ(g_trace.counts.size(), 1u);
                    own = g_trace.counts.begin()->first;
                }
                ASSERT_EQ(sqlite3_exec(own, "BEGIN IMMEDIATE;UPDATE meta SET value=0", nullptr,
                                       nullptr, nullptr),
                          SQLITE_OK);
                EXPECT_TRUE(way.run(*store, job));
                EXPECT_TRUE(sqlite3_get_autocommit(own));
            });
        EXPECT_EQ(clean(path), 1);
        const auto saved = std::string(way.name) == "save";
        EXPECT_EQ(films(path), sorted_ids(saved ? new_ : old_));
        EXPECT_EQ(Traced::running("quick_check"), 0u);
    }
}
// SQLITE_IOERR_NOMEM: the drive is fine there too.
TEST_F(SourceStoreMemory, NoneInAReadOrWriteOfTheDrive)
{
    const io_vfs::Scope io;
    io_vfs::fail_with = SQLITE_IOERR_NOMEM;
    for (const auto &way : ways())
        for (const bool reads : {false, true})
        {
            if (std::string(way.name) == "read" && !reads)
                continue;
            each(
                way, false,
                [&](std::uint64_t at)
                {
                    io_vfs::fail_once = true;
                    if (reads)
                        io_vfs::fail_read_from = io_vfs::counts.reads + at;
                    else
                        io_vfs::fail_from = io_vfs::counts.writes + io_vfs::counts.syncs + at;
                },
                [&]
                {
                    return reads
                               ? io_vfs::counts.reads >= io_vfs::fail_read_from
                               : io_vfs::counts.writes + io_vfs::counts.syncs >= io_vfs::fail_from;
                },
                [] { io_vfs::fail_from = io_vfs::fail_read_from = 0; });
            if (HasFailure())
                return;
        }
}

// What SQLite refuses is our mistake, or a damaged file's rows: said once, and checked only where
// the file may be to blame. The lists stay either way.
TEST_F(SourceStoreMemory, ARefusedStatementIsLogged)
{
    static std::vector<std::string> logged;
    const auto log = ptv::diag::set_log([](const char *line) { logged.emplace_back(line); });
    for (const int code : {SQLITE_MISUSE, SQLITE_CONSTRAINT})
        for (const auto &way : ways())
        {
            if (std::string(way.name) == "read")
                continue;
            SCOPED_TRACE(std::string(way.name) + " " + std::to_string(code));
            std::ofstream(path, std::ios::binary) << good_;
            logged.clear();
            const Traced traced;
            work(
                [&](Job &job)
                {
                    const io_vfs::Scope io;
                    auto store = open(path, Role::writer, job);
                    ASSERT_TRUE(store);
                    io_vfs::fail_with = code;
                    io_vfs::fail_once = true;
                    io_vfs::fail_from = io_vfs::counts.writes + io_vfs::counts.syncs + 1;
                    if (std::string(way.name) == "save")
                    {
                        auto why = Fault::none;
                        EXPECT_FALSE(store->write(Kind::movies, 2000, job, {}, &why));
                        EXPECT_EQ(why, Fault::failed);
                    }
                    else
                        EXPECT_FALSE(way.run(*store, job));
                    EXPECT_EQ(clean(path), code == SQLITE_MISUSE);
                    EXPECT_EQ(all_titles(*store, job), sorted_ids(old_));
                    EXPECT_TRUE(save(*store, job, Kind::movies, new_));
                    store.reset();
                    EXPECT_TRUE(open(path, Role::writer, job));
                });
            EXPECT_EQ(std::count(logged.begin(), logged.end(),
                                 "source store: SQLite refused what it was asked, error " +
                                     std::to_string(code)),
                      1);
            EXPECT_EQ(Traced::running("quick_check"), code == SQLITE_MISUSE ? 0u : 1u);
            EXPECT_EQ(films(path), sorted_ids(new_));
            EXPECT_FALSE(fs::exists(path + ".bad"));
        }
    ptv::diag::set_log(log);
}

// Looking for that number goes down each table once, and through none.
TEST_F(SourceStoreDamage, ASaveBeginsWithFewReads)
{
    const auto pages = fs::file_size(path) / 8192;
    work(
        [&](Job &job)
        {
            const io_vfs::Scope io;
            const auto store = open(path, Role::writer, job);
            ASSERT_TRUE(store);
            store->rest();
            const auto before = io_vfs::counts.reads;
            EXPECT_TRUE(store->write(Kind::movies, 2000, job));
            EXPECT_LT(io_vfs::counts.reads - before, 30u);
            EXPECT_GT(pages, 60u);
        });
}

// The number kept for the next generation is damaged, which quick_check passes: no save may write
// among another list's rows, or fail over them.
TEST_F(SourceStoreMemory, ALostGenerationNumberIsFoundAgain)
{
    first_list(numbered("live", 90), Kind::live);
    for (const char *kept : {"0", "NULL", "'x'", "9223372036854775807", "-5"})
    {
        SCOPED_TRACE(kept);
        change(path, ("UPDATE meta SET value=" + std::string(kept) + " WHERE key='gen'").c_str());
        first_list(new_, Kind::series);
        work(
            [&](Job &job)
            {
                const auto store = open(path, Role::reader, job);
                ASSERT_TRUE(store);
                TitleQuery series;
                series.kind = Kind::series;
                EXPECT_EQ(all_titles(*store, job, series), sorted_ids(new_));
                EXPECT_EQ(all_titles(*store, job), sorted_ids(old_));
                EXPECT_EQ(found(*store, job, "new"), sorted_ids(new_));
                EXPECT_EQ(found(*store, job, "old"), sorted_ids(old_));
            });
    }
}
// ---- list notes, whole-list reads, and files set aside ----
class SourceStoreList : public SourceStoreTest
{
  protected:
    static bool save_live(SourceStore &store, Job &job, std::span<const ChannelIn> rows,
                          std::uint64_t saved = 1000, ListNote note = {})
    {
        const auto writer = store.write(Kind::live, saved, job, std::move(note));
        return writer && writer->stage(rows) && order(*writer) && writer->flip();
    }
    static std::vector<std::string> scanned(const SourceStore &store, Job &job, unsigned limit,
                                            Read *state)
    {
        auto scan = store.scan();
        std::vector<ChannelRow> rows;
        for (std::size_t before = 0;; before = rows.size())
        {
            *state = scan.next(job, &rows, limit);
            EXPECT_LE(rows.size() - before, limit);
            if (*state != Read::ok || rows.size() == before)
                break;
        }
        std::vector<std::string> ids;
        for (const auto &row : rows)
            ids.push_back(row.id);
        return ids;
    }
    // A file of another build's layout, with this source's films.
    void foreign(const std::vector<Title> &rows)
    {
        fs::remove(path);
        first_list(rows);
        change(path, "PRAGMA user_version=3");
    }
    std::string bytes_of(const std::string &file) const
    {
        std::ifstream in(file, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    }
};

TEST_F(SourceStoreList, AScanGivesEveryChannelInTheProvidersOrder)
{
    std::vector<std::string> ids, names;
    for (int i = 0; i < 4500; ++i)
    {
        ids.push_back("c" + std::to_string(i * 7919 % 4501));
        names.push_back("Name " + std::to_string(i % 97));
    }
    const std::vector<AltIn> two = {{"u1", "g1"}, {"u2", "g2"}}, one = {{"u3", ""}};
    std::vector<ChannelIn> in(ids.size());
    for (std::size_t i = 0; i < in.size(); ++i)
    {
        in[i].id = ids[i];
        in[i].name = names[i];
        if (i % 5 == 0)
            in[i].alts = two;
        else if (i % 1999 == 1)
            in[i].alts = one;
    }
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            ASSERT_TRUE(save_live(*store, job, in));
            const Traced traced;
            const auto reader = open(path, Role::reader, job);
            auto state = Read::failed;
            for (const unsigned limit : {2000u, 700u})
            {
                EXPECT_EQ(scanned(*reader, job, limit, &state), ids);
                EXPECT_EQ(state, Read::ok);
                change(path, "UPDATE list SET keys=keys+1"); // stale keys don't matter
            }
            // One look at the alternates a batch, not one a row.
            EXPECT_LT(Traced::running("FROM alt"), 40u);
            std::vector<ChannelRow> rows;
            auto scan = reader->scan();
            while (rows.size() < 4500 && scan.next(job, &rows) == Read::ok)
                ;
            ASSERT_EQ(rows.size(), 4500u);
            for (std::size_t i = 0; i < rows.size(); ++i)
            {
                ASSERT_EQ(rows[i].alts.size(), in[i].alts.size()) << i;
                for (std::size_t at = 0; at < rows[i].alts.size(); ++at)
                    ASSERT_EQ(rows[i].alts[at].url + rows[i].alts[at].group,
                              std::string(in[i].alts[at].url) + std::string(in[i].alts[at].group));
            }
        });
}

TEST_F(SourceStoreList, AScanEndsWhenANewerListTakesItsPlace)
{
    const auto rows = numbered("live", 30);
    first_list(rows, Kind::live);
    work(
        [&](Job &job)
        {
            const auto reader = open(path, Role::reader, job);
            auto scan = reader->scan();
            std::vector<ChannelRow> out;
            ASSERT_EQ(scan.next(job, &out, 10), Read::ok);
            const auto store = open(path, Role::writer, job);
            ASSERT_TRUE(save(*store, job, Kind::live, rows, 2000));
            EXPECT_EQ(scan.next(job, &out, 10), Read::changed);
            EXPECT_EQ(out.size(), 10u);
            ASSERT_TRUE(
                store->mark(job, Kind::live, reader->info(job, Kind::live).gen, Origin::rejected));
            EXPECT_EQ(scan.next(job, &out, 10), Read::none);
        });
}

TEST_F(SourceStoreList, ChannelsAreFoundByIdWithTheirAlternates)
{
    const std::vector<AltIn> alts = {{"u1", "g1"}};
    std::vector<ChannelIn> in(3);
    in[0].id = "a", in[1].id = "b", in[2].id = "c";
    in[0].name = in[1].name = in[2].name = "Same";
    in[1].alts = alts;
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            const std::vector<std::string_view> ids = {"c", "none", "b"};
            EXPECT_EQ(store->channels_by_id(job, ids).state, Read::none);
            ASSERT_TRUE(save_live(*store, job, in));
            change(path, "UPDATE list SET keys=keys+1");
            // Two under one hash.
            change(path, "UPDATE entry SET a=(SELECT a FROM entry WHERE ix=1 AND at=2) "
                         "WHERE ix=1 AND at=0");
            const auto found = store->channels_by_id(job, ids);
            EXPECT_EQ(found.state, Read::ok);
            ASSERT_EQ(found.rows.size(), 2u);
            EXPECT_EQ(found.rows[0].id + found.rows[1].id, "cb");
            ASSERT_EQ(found.rows[1].alts.size(), 1u);
            EXPECT_EQ(found.rows[1].alts[0].url, "u1");
            EXPECT_TRUE(found.rows[0].alts.empty());
        });
}

TEST_F(SourceStoreList, ANoteIsKeptWithItsListAlone)
{
    const auto rows = numbered("live", 5);
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            auto why = Fault::none;
            ListNote large;
            large.known.assign(ListNote::kMostKnown + 1, 'k');
            EXPECT_FALSE(store->write(Kind::live, 1, job, large, &why));
            EXPECT_EQ(why, Fault::note_too_long);
            large.known.pop_back();
            large.extra.assign(ListNote::kMostExtra + 1, 'e');
            EXPECT_FALSE(store->write(Kind::live, 1, job, large, &why));
            large.extra.pop_back();
            large.behind = true;
            large.origin = Origin::copied;
            std::vector<ChannelIn> in(1);
            in[0].id = "a";
            ASSERT_TRUE(save_live(*store, job, in, 1, large));
            {
                // One that is cut leaves it.
                const auto writer = store->write(Kind::live, 2, job, {});
                ASSERT_TRUE(writer && writer->stage(std::span<const ChannelIn>(in)));
            }
            change(path, "UPDATE list SET keys=keys+1");
            auto info = store->info(job, Kind::live);
            EXPECT_EQ(info.state, Read::stale); // every field all the same
            EXPECT_EQ(info.rows, 1);
            EXPECT_EQ(info.note.known, large.known);
            EXPECT_EQ(info.note.extra, large.extra);
            EXPECT_TRUE(info.note.behind);
            EXPECT_TRUE(store->mark(job, Kind::live, info.gen, Origin::verified));
            EXPECT_EQ(store->info(job, Kind::live).note.origin, Origin::verified);
            EXPECT_TRUE(store->info(job, Kind::live).note.behind);
            ASSERT_TRUE(save(*store, job, Kind::live, rows, 2));
            EXPECT_FALSE(store->mark(job, Kind::live, info.gen, Origin::rejected)); // not current
            info = store->info(job, Kind::live);
            EXPECT_EQ(info.state, Read::ok);
            EXPECT_EQ(info.note.origin, Origin::native);
            EXPECT_FALSE(info.note.behind);
            EXPECT_EQ(info.note.known + info.note.extra, "");
            EXPECT_FALSE(
                open(path, Role::reader, job)->mark(job, Kind::live, info.gen, Origin::rejected));
            const auto writer = store->write(Kind::movies, 3, job);
            EXPECT_FALSE(store->mark(job, Kind::live, info.gen, Origin::rejected)); // a save runs
        });
    EXPECT_EQ(clean(path), 1);
}

TEST_F(SourceStoreList, ARejectedListIsNoneAndPruned)
{
    const auto films_there = numbered("film", 20);
    first_list(films_there);
    first_list(numbered("live", 50), Kind::live);
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            const auto gen = store->info(job, Kind::live).gen;
            ASSERT_TRUE(store->mark(job, Kind::live, gen, Origin::rejected));
            EXPECT_EQ(store->info(job, Kind::live).state, Read::none);
            EXPECT_EQ(store->channels(job, {}).state, Read::none);
            EXPECT_TRUE(store->prune(job));
            // Its rows are gone: it is no list again.
            EXPECT_FALSE(store->mark(job, Kind::live, gen, Origin::verified));
            EXPECT_EQ(store->info(job, Kind::live).state, Read::none);
            EXPECT_EQ(all_titles(*store, job), sorted_ids(films_there));
        });
    EXPECT_EQ(number(path, "SELECT count(*) FROM channel"), 0);
    // A file with nothing else is as one whose first save was cut.
    fs::remove(path);
    first_list(numbered("live", 50), Kind::live);
    work(
        [&](Job &job)
        {
            {
                const auto store = open(path, Role::writer, job);
                ASSERT_TRUE(store->mark(job, Kind::live, 1, Origin::rejected));
            }
            EXPECT_EQ(opening(path, Role::reader, job), Opened::none);
            EXPECT_TRUE(open(path, Role::writer, job));
        });
    EXPECT_EQ(number(path, "SELECT count(*) FROM channel"), 0);
}

TEST_F(SourceStoreList, FirstSeenIsTheCallersOrTheOldLists)
{
    std::vector<ChannelIn> in(2);
    in[0].id = "given";
    in[1].id = "left";
    in[0].first_seen = 40;
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            const auto seen = [&]
            {
                const std::vector<std::string_view> ids = {"given", "left"};
                const auto rows = store->channels_by_id(job, ids).rows;
                return std::pair(rows[0].first_seen, rows[1].first_seen);
            };
            ASSERT_TRUE(save_live(*store, job, in, 100));
            EXPECT_EQ(seen(), std::pair(std::int64_t{40}, std::int64_t{100}));
            in[0].first_seen = 30;
            ASSERT_TRUE(save_live(*store, job, in, 200));
            EXPECT_EQ(seen(), std::pair(std::int64_t{30}, std::int64_t{100}));
        });
}

// Another build's file is back whole whenever the save that was to replace it did not end.
TEST_F(SourceStoreList, AForeignFileIsKeptUntilTheNewListIsThere)
{
    const auto rows = numbered("film", 300);
    foreign(rows);
    const auto before = bytes_of(path);
    const auto old = path + ".old";
    const auto cut = [&](Job &job, bool full)
    {
        const io_vfs::Scope io;
        const auto store = open(path, Role::writer, job);
        ASSERT_TRUE(store);
        EXPECT_EQ(bytes_of(old), before);
        const auto writer = store->write(Kind::movies, 2, job);
        ASSERT_TRUE(writer && stage(*writer, rows));
        if (full)
        {
            io_vfs::fail_from = io_vfs::counts.writes + io_vfs::counts.syncs + 1;
            EXPECT_FALSE(order(*writer) && writer->flip());
            EXPECT_EQ(writer->fault(), Fault::full);
            io_vfs::fail_from = 0;
        }
    };
    for (const bool full : {false, true})
    {
        work([&](Job &job) { cut(job, full); });
        EXPECT_EQ(bytes_of(path), before) << full;
        EXPECT_FALSE(fs::exists(old));
    }
    work(
        [&](Job &job)
        {
            { // a writer that wrote nothing, too
                EXPECT_TRUE(open(path, Role::writer, job));
                EXPECT_EQ(bytes_of(path), before);
            }
            const auto store = open(path, Role::writer, job);
            const auto writer = store->write(Kind::movies, 2, job);
            ASSERT_TRUE(writer && stage(*writer, rows) && order(*writer));
            EXPECT_TRUE(fs::exists(old));
            EXPECT_TRUE(writer->flip());
            EXPECT_FALSE(fs::exists(old));
        });
    EXPECT_EQ(films(path), sorted_ids(rows));
}

// ---- files of several builds ----
// The latest turn of each list over all files there, by looking at copies.
class SourceStoreBuilds : public SourceStoreList
{
  protected:
    using Turns = std::array<std::int64_t, 3>;
    // The part of a file that never changes, as any build may write it: with it, a layout number
    // and tables this one knows nothing of.
    void other_build(const std::string &file, int layout, const Turns &turns) const
    {
        fs::remove(file);
        std::ofstream(file).close();
        change(file, "PRAGMA page_size=8192;PRAGMA application_id=1347704403;PRAGMA user_version=" +
                         std::to_string(layout) +
                         ";CREATE TABLE kept(list INTEGER PRIMARY KEY,turn INTEGER);"
                         "CREATE TABLE rows(a,b,c);INSERT INTO rows VALUES(1,2,3)");
        for (std::size_t kind = 0; kind < turns.size(); ++kind)
            if (turns[kind] != 0)
                change(file, "INSERT INTO kept VALUES(" + std::to_string(kind) + "," +
                                 std::to_string(turns[kind]) + ")");
    }
    // This build's, with those lists.
    void this_build(const std::string file, const Turns &turns) // may be `path`, changed here
    {
        const auto place = std::exchange(path, dir + "/made.sqlite3");
        fs::remove(path);
        for (const auto kind : {Kind::live, Kind::movies, Kind::series})
            if (turns[static_cast<std::size_t>(kind)] != 0)
                first_list(numbered("ours", 30), kind);
        for (std::size_t kind = 0; kind < turns.size(); ++kind)
            if (turns[kind] != 0)
                change(path, "UPDATE kept SET turn=" + std::to_string(turns[kind]) +
                                 " WHERE list=" + std::to_string(kind));
        change(path, "DELETE FROM meta WHERE key='order'"); // it goes by those turns
        fs::rename(path, file);
        path = place;
    }
    static constexpr const char *kNames[] = {"",      ".old",  ".old2", ".old3", ".old4",
                                             ".old5", ".old6", ".old7", ".old8", ".old9"};
    using State = std::map<std::string, std::string>; // by ending
    State state_now() const
    {
        State now;
        for (const auto &file : files())
            if (file.starts_with(fs::path(path).filename().string()))
                now[file.substr(fs::path(path).filename().string().size())] =
                    bytes_of(dir + "/" + file);
        return now;
    }
    void put_state(const State &state) const
    {
        for (const auto &[ending, bytes] : state_now())
            fs::remove(path + ending);
        for (const auto &[ending, bytes] : state)
            std::ofstream(path + ending, std::ios::binary) << bytes;
    }
    // layout -> its turns, for each file; a cut transaction is taken back in a copy.
    std::vector<std::pair<int, Turns>> held(const State &state) const
    {
        std::vector<std::pair<int, Turns>> all;
        const auto copy = dir + "/look";
        for (const char *name : kNames)
        {
            if (!state.contains(name))
                continue;
            fs::remove(copy);
            fs::remove(copy + "-journal");
            std::ofstream(copy, std::ios::binary) << state.at(name);
            if (const auto journal = std::string(name) + "-journal"; state.contains(journal))
                std::ofstream(copy + "-journal", std::ios::binary) << state.at(journal);
            Turns turns{};
            sqlite3 *db = nullptr;
            sqlite3_open(copy.c_str(), &db);
            sqlite3_exec(
                db, "SELECT list,turn FROM kept WHERE list>=0",
                [](void *out, int, char **values, char **)
                {
                    (*static_cast<Turns *>(out))[static_cast<std::size_t>(std::atoi(values[0]))] =
                        std::atoll(values[1]);
                    return 0;
                },
                &turns, nullptr);
            int layout = 0;
            sqlite3_exec(
                db, "PRAGMA user_version",
                [](void *out, int, char **values, char **)
                {
                    *static_cast<int *>(out) = std::atoi(values[0]);
                    return 0;
                },
                &layout, nullptr);
            sqlite3_close(db);
            all.emplace_back(layout, turns);
        }
        fs::remove(copy);
        fs::remove(copy + "-journal");
        return all;
    }
    static bool save_noted(SourceStore &store, Job &job, Kind kind, Origin origin, bool behind)
    {
        ListNote note;
        note.origin = origin;
        note.behind = behind;
        const auto writer = store.write(kind, 1000, job, note);
        const auto rows = numbered("noted", 20);
        return writer &&
               (kind == Kind::live ? stage_channels(*writer, rows) : stage(*writer, rows)) &&
               order(*writer) && writer->flip();
    }
    bool quiet_ = false;             // while another build is at it
    std::function<void()> on_saved_; // after each save of save_all()
    // Another build in turn saves a list, with what is in the place put aside. No step of ours.
    void another_builds(int layout, Kind kind)
    {
        quiet_ = true;
        const auto step = std::exchange(g_file_step, nullptr);
        const auto write = std::exchange(io_vfs::before_write, nullptr);
        const auto sync = std::exchange(io_vfs::before_sync, nullptr);
        auto turns = Turns{};
        turns[static_cast<std::size_t>(kind)] =
            latest(state_now())[static_cast<std::size_t>(kind)] + 1;
        const auto *const place = std::ranges::find_if(kNames, [&](const char *name)
                                                       { return !fs::exists(path + name); });
        ASSERT_NE(place, std::end(kNames));
        fs::rename(path, path + *place);
        other_build(path, layout, turns);
        if (g_folder_sync)
            (void)g_folder_sync(); // long ago
        quiet_ = false;
        g_file_step = step;
        io_vfs::before_write = write;
        io_vfs::before_sync = sync;
    }
    struct Way
    {
        const char *name;
        std::function<void()> prepare;
        std::function<void(Job &)> run;
    };
    std::vector<Way> ways()
    {
        const auto rows = numbered("new", 60);
        const auto save_all = [this, rows](Job &job, std::initializer_list<Kind> kinds)
        {
            const auto store = open(path, Role::writer, job);
            ASSERT_TRUE(store);
            for (const auto kind : kinds)
            {
                ASSERT_TRUE(save(*store, job, kind, rows));
                if (on_saved_)
                    on_saved_();
            }
        };
        return {
            {"over another build's", [this] { other_build(path, 3, {4, 5, 6}); },
             [save_all](Job &job) { save_all(job, {Kind::live, Kind::movies, Kind::series}); }},
            {"over another build's, nothing saved", [this] { other_build(path, 3, {4, 5, 6}); },
             [save_all](Job &job) { save_all(job, {}); }},
            {"over a later one, with ours aside",
             [this]
             {
                 this_build(path + ".old", {1, 2, 3});
                 other_build(path, 3, {4, 0, 0});
             },
             [save_all](Job &job) { save_all(job, {Kind::movies, Kind::live}); }},
            {"three builds",
             [this]
             {
                 this_build(path + ".old2", {4, 5, 0});
                 other_build(path + ".old", 1, {1, 2, 3});
                 other_build(path, 3, {7, 0, 0});
             },
             [save_all](Job &job) { save_all(job, {Kind::live, Kind::movies}); }},
            {"a full drive", [this] { other_build(path, 3, {4, 5, 6}); },
             [this, rows](Job &job)
             {
                 const auto store = open(path, Role::writer, job);
                 io_vfs::fail_from = io_vfs::counts.writes + io_vfs::counts.syncs + 9;
                 EXPECT_FALSE(save(*store, job, Kind::live, rows));
                 io_vfs::fail_from = 0;
             }},
            {"over another build's, all places taken",
             [this]
             {
                 other_build(path, 3, {4, 0, 7});
                 other_build(path + ".old", 4, {1, 8, 0});
                 other_build(path + ".old2", 5, {3, 5, 6});
                 change(path + ".old2", "INSERT INTO kept VALUES(-1,3)");
                 other_build(path + ".old3", 6, {2, 2, 2});
             },
             [save_all](Job &job) { save_all(job, {Kind::live, Kind::movies, Kind::series}); }},
            {"copied beside later ones",
             [this]
             {
                 other_build(path, 3, {4, 5, 0});
                 this_build(path + ".old", {1, 2, 3});
             },
             [this, rows](Job &job)
             {
                 const auto store = open(path, Role::writer, job);
                 ASSERT_TRUE(store);
                 EXPECT_TRUE(save_noted(*store, job, Kind::movies, Origin::copied, false));
                 EXPECT_TRUE(save_noted(*store, job, Kind::live, Origin::native, true));
                 EXPECT_TRUE(save(*store, job, Kind::live, rows));
             }},
            {"with nothing aside", [this] { this_build(path, {4, 5, 6}); },
             [save_all](Job &job) { save_all(job, {Kind::live, Kind::movies}); }},
            {"three builds in turn", [this] { this_build(path, {1, 2, 3}); },
             [this, save_all](Job &job)
             {
                 for (const auto kind : {Kind::live, Kind::movies, Kind::live})
                 {
                     another_builds(3, kind);
                     another_builds(4, Kind::movies);
                     save_all(job, {kind});
                 }
             }},
        };
    }
    static std::int64_t latest_of(const Turns &turns)
    {
        return *std::ranges::max_element(turns);
    }
    Turns latest(const State &state) const
    {
        Turns latest{};
        for (const auto &[layout, turns] : held(state))
            for (std::size_t kind = 0; kind < latest.size(); ++kind)
                latest[kind] = std::max(latest[kind], turns[kind]);
        return latest;
    }
};

// Fixed for good: files with it are on consoles, and other builds read them.
TEST_F(SourceStoreBuilds, ThePartEveryBuildReadsNeverChanges)
{
    this_build(path, {4, 0, 9});
    EXPECT_EQ(number(path, "SELECT count(*) FROM sqlite_master WHERE sql="
                           "'CREATE TABLE kept(list INTEGER PRIMARY KEY,turn INTEGER)'"),
              1);
    EXPECT_EQ(number(path, "PRAGMA application_id"), 0x50545653);
    EXPECT_EQ(number(path, "PRAGMA user_version"), 2);
    EXPECT_EQ(number(path, "SELECT group_concat(list||'='||turn)='0=4,2=9' FROM kept"), 1);
    work(
        [&](Job &job) {
            ASSERT_TRUE(save(*open(path, Role::writer, job), job, Kind::movies, numbered("m", 5)));
        });
    EXPECT_EQ(number(path, "SELECT turn FROM kept WHERE list=1"), 10);
}

// What is in the file's place and aside, and after an open by a reader and by a writer that saves
// nothing.
TEST_F(SourceStoreBuilds, TheBestFileIsInPlaceAndNoLatestListGoes)
{
    struct File
    {
        int layout = 0; // 0: none
        Turns turns{};
    };
    struct Case
    {
        const char *name;
        std::vector<File> files;                // in place, .old, ...
        int in_place;                           // the layout afterwards
        std::size_t after_reader, after_writer; // files
    };
    const Case cases[] = {
        {"its first save was cut", {{3, {}}, {2, {1, 2, 3}}}, 2, 1, 1},
        {"cut, and nothing of ours", {{2, {}}, {3, {1, 2, 3}}}, 3, 1, 1},
        {"between two renames", {{}, {2, {1, 2, 3}}}, 2, 1, 1},
        {"a newer build's is later", {{3, {4, 5, 6}}, {2, {1, 2, 3}}}, 2, 2, 2},
        {"later, live only", {{3, {4, 0, 0}}, {2, {1, 2, 3}}}, 2, 2, 2},
        {"ours is later", {{2, {4, 5, 6}}, {3, {1, 2, 3}}}, 2, 2, 1},
        {"ours is later, live only", {{2, {4, 0, 0}}, {3, {1, 2, 3}}}, 2, 2, 2},
        {"three builds, the middle one here", {{3, {7, 0, 0}}, {1, {1, 2, 3}}}, 3, 2, 2},
        {"three, with one of ours", {{3, {7, 0, 0}}, {1, {1, 2, 3}}, {2, {4, 5, 0}}}, 2, 3, 3},
        {"three, all before ours", {{2, {7, 8, 9}}, {1, {1, 2, 3}}, {3, {4, 5, 6}}}, 2, 3, 1},
        {"three, cut", {{4, {}}, {1, {1, 2, 3}}, {3, {4, 5, 6}}}, 3, 2, 2},
    };
    for (const auto &c : cases)
        for (const auto role : {Role::reader, Role::writer})
        {
            SCOPED_TRACE(std::string(c.name) + (role == Role::reader ? ", reader" : ", writer"));
            put_state({});
            for (std::size_t at = 0; at < c.files.size(); ++at)
                if (const auto &file = c.files[at]; file.layout == 2 && latest_of(file.turns) != 0)
                    this_build(path + kNames[at], file.turns);
                else if (file.layout == 2) // a cut one of ours
                    work([&](Job &job) { EXPECT_TRUE(open(path, Role::writer, job)); });
                else if (file.layout != 0)
                    other_build(path + kNames[at], file.layout, file.turns);
            const auto before = latest(state_now());
            for (int again = 0; again < 2; ++again) // and then it stays so
            {
                work(
                    [&](Job &job)
                    {
                        EXPECT_EQ(opening(path, role, job), role == Role::writer || c.in_place == 2
                                                                ? Opened::ok
                                                                : Opened::none);
                    });
                const auto now = state_now();
                const auto files_now = held(now);
                EXPECT_EQ(latest(now), before);
                ASSERT_FALSE(files_now.empty());
                EXPECT_TRUE(now.contains(""));
                EXPECT_EQ(files_now[0].first, c.in_place);
                EXPECT_EQ(files_now.size(), role == Role::reader ? c.after_reader : c.after_writer);
            }
        }
}

TEST_F(SourceStoreBuilds, AFileGoesOnceEachOfItsListsHasALaterOne)
{
    const auto rows = numbered("new", 20);
    other_build(path, 3, {4, 5, 6});
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            // Neither is a list.
            const EpisodeRow episode{1, 1, "e", "", "", "", ""};
            const Details details{"d", "", "", "", "", true};
            ASSERT_TRUE(store->save_episodes(job, "x", 1, {&episode, 1}));
            ASSERT_TRUE(store->save_details(job, {&details, 1}));
        });
    EXPECT_EQ(held(state_now()), (std::vector<std::pair<int, Turns>>{{3, {4, 5, 6}}}));
    for (const auto kind : {Kind::live, Kind::movies, Kind::series})
    {
        EXPECT_EQ(held(state_now()).size(), kind == Kind::live ? 1u : 2u);
        work([&](Job &job) { ASSERT_TRUE(save(*open(path, Role::writer, job), job, kind, rows)); });
    }
    EXPECT_EQ(held(state_now()), (std::vector<std::pair<int, Turns>>{{2, {7, 8, 9}}}));
    // One that can't tell stays: it may be the only copy.
    put_state({});
    first_list(rows);
    change(path, "DROP TABLE kept;PRAGMA user_version=1");
    const auto before = bytes_of(path);
    for (const auto kind : {Kind::movies, Kind::live, Kind::series})
    {
        work([&](Job &job) { ASSERT_TRUE(save(*open(path, Role::writer, job), job, kind, rows)); });
        EXPECT_EQ(bytes_of(path + ".old"), before);
    }
}

// Killed at every write, sync, rename and delete: no open after it loses the latest of any list,
// and none was lost before it.
TEST_F(SourceStoreBuilds, NoCutLosesTheLatestOfAnyList)
{
    for (const auto &way : ways())
    {
        SCOPED_TRACE(way.name);
        put_state({});
        way.prepare();
        std::vector<State> states;
        const auto keep = [&]
        {
            if (auto now = state_now(); states.empty() || states.back() != now)
                states.push_back(std::move(now));
        };
        work(
            [&](Job &job)
            {
                const io_vfs::Scope io;
                io_vfs::before_write = io_vfs::before_sync = [&](const std::string &) { keep(); };
                g_file_step = keep;
                way.run(job);
                g_file_step = nullptr;
            });
        keep();
        ASSERT_GT(states.size(), 3u);
        Turns so_far{};
        for (std::size_t at = 0; at < states.size(); ++at)
        {
            const auto there = latest(states[at]);
            for (std::size_t kind = 0; kind < there.size(); ++kind)
                EXPECT_GE(there[kind], so_far[kind]) << at;
            so_far = there;
            for (const auto role : {Role::reader, Role::writer})
            {
                put_state(states[at]);
                work([&](Job &job) { (void)opening(path, role, job); });
                const auto now = state_now();
                EXPECT_EQ(latest(now), there)
                    << at << (role == Role::reader ? " reader" : " writer");
                if (latest_of(there) != 0) // a list is in the file's place
                    EXPECT_NE(latest_of(held(now).front().second), 0) << at;
                EXPECT_FALSE(fs::exists(path + ".bad"));
            }
            if (HasFailure())
                return;
        }
    }
}

// What a power cut may leave of a folder: whatever was made, renamed or deleted there since it was
// last synced may be undone, each for itself. What was written to a file is there.
class Unsynced
{
  public:
    using State = std::map<std::string, std::string>; // by ending
    explicit Unsynced(std::string path) : path_(std::move(path))
    {
        sync();
    }
    void step(const std::string &from, const std::string &to)
    {
        if (!from.starts_with(path_))
            return;
        look();
        const auto name = from.substr(path_.size());
        const auto found = now_.find(name);
        if (found == now_.end())
            return;
        const int file = found->second;
        const auto place = to.empty() ? name : to.substr(path_.size());
        if (const auto there = now_.find(place); there != now_.end())
            gone_[there->second] = read(place);
        now_.erase(name);
        if (!to.empty())
            now_[place] = file;
        since_.push_back({name, to.empty() ? std::nullopt : std::optional(place), file});
    }
    void sync()
    {
        look();
        synced_ = now_;
        since_.clear();
    }
    std::set<State> after_a_cut()
    {
        look();
        std::set<State> states;
        std::map<int, std::string> bytes = gone_;
        for (const auto &[name, file] : now_)
            bytes[file] = read(name);
        EXPECT_LT(since_.size(), 12u);
        for (unsigned kept = 0; kept < 1u << since_.size(); ++kept)
        {
            auto names = synced_;
            for (std::size_t at = 0; at < since_.size(); ++at)
                if (const auto &[from, to, file] = since_[at]; (kept >> at & 1) != 0)
                {
                    if (const auto there = names.find(from);
                        there != names.end() && there->second == file)
                        names.erase(there);
                    if (to)
                        names[*to] = file;
                }
            State state;
            for (const auto &[name, file] : names)
                state[name] = bytes[file];
            states.insert(std::move(state));
        }
        return states;
    }

  private:
    struct Change
    {
        std::string from;
        std::optional<std::string> to; // none: deleted; the same: made
        int file;
    };
    std::string read(const std::string &ending) const
    {
        std::ifstream file(path_ + ending, std::ios::binary);
        return {std::istreambuf_iterator<char>(file), {}};
    }
    void look() // for new ones
    {
        const auto base = fs::path(path_).filename().string();
        for (const auto &entry : fs::directory_iterator(fs::path(path_).parent_path()))
            if (const auto name = entry.path().filename().string(); name.starts_with(base))
                if (const auto ending = name.substr(base.size()); !now_.contains(ending))
                {
                    now_[ending] = ++files_;
                    since_.push_back({ending, ending, files_});
                }
    }
    const std::string path_;
    std::map<std::string, int> now_, synced_;
    std::map<int, std::string> gone_;
    std::vector<Change> since_;
    int files_ = 0;
};

// The power goes at any moment: whatever of the folder's changes the drive has by then, each list
// there was is there, and so is one whose save has ended.
TEST_F(SourceStoreBuilds, NoPowerCutLosesTheLatestOfAnyList)
{
    for (const auto &way : ways())
    {
        SCOPED_TRACE(way.name);
        put_state({});
        way.prepare();
        std::map<State, Turns> states; // and what each must hold
        Turns safe = latest(state_now());
        work(
            [&](Job &job)
            {
                Unsynced folder(path);
                const io_vfs::Scope io;
                const auto keep = [&]
                {
                    if (quiet_)
                        return;
                    const auto step = std::exchange(g_file_change, nullptr);
                    for (const auto &state : folder.after_a_cut())
                    {
                        auto &must = states[state]; // the same may be left later, when more is safe
                        for (std::size_t kind = 0; kind < safe.size(); ++kind)
                            must[kind] = std::max(must[kind], safe[kind]);
                    }
                    g_file_change = step;
                };
                io_vfs::before_write = io_vfs::before_sync = [&](const std::string &) { keep(); };
                g_file_change = [&](const std::string &from, const std::string &to)
                {
                    keep();
                    folder.step(from, to);
                };
                g_folder_sync = [&]
                {
                    keep();
                    folder.sync();
                    const auto step = std::exchange(g_file_change, nullptr);
                    if (const auto now = state_now(); !now.contains("-journal")) // committed
                        safe = latest(now);
                    g_file_change = step;
                    return 0;
                };
                on_saved_ = [&]
                {
                    const auto change = std::exchange(g_file_change, nullptr);
                    safe = latest(state_now());
                    g_file_change = change;
                };
                way.run(job);
                keep();
                on_saved_ = nullptr;
                g_file_change = nullptr;
                g_folder_sync = nullptr;
            });
        ASSERT_GT(states.size(), 10u);
        for (const auto &[state, held_then] : states)
            for (const auto role : {Role::reader, Role::writer})
            {
                put_state(state);
                work([&](Job &job) { (void)opening(path, role, job); });
                const auto now = latest(state_now());
                for (std::size_t kind = 0; kind < now.size(); ++kind)
                    EXPECT_GE(now[kind], held_then[kind]);
                if (HasFailure())
                {
                    for (const auto &[ending, bytes] : state)
                        ADD_FAILURE() << "file" << ending << ' ' << bytes.size();
                    return;
                }
            }
    }
}

// Whether a save outlasts a power cut is not known: nothing goes for it in this run.
TEST_F(SourceStoreBuilds, NothingGoesForASaveThatMayBeUndone)
{
    for (const int error : {EIO, EINVAL}) // it failed; there is no such thing here
    {
        SCOPED_TRACE(error);
        put_state({});
        this_build(path, {4, 5, 6});
        other_build(path + ".old", 3, {10, 11, 12});
        const auto old = bytes_of(path + ".old");
        g_folder_sync = [&] { return error; };
        work(
            [&](Job &job)
            {
                for (int time = 0; time < 2; ++time)
                {
                    const auto store = open(path, Role::writer, job);
                    ASSERT_TRUE(store);
                    for (const auto kind : {Kind::live, Kind::movies, Kind::series})
                        EXPECT_TRUE(save(*store, job, kind, numbered("new", 5)));
                    EXPECT_EQ(bytes_of(path + ".old"), old) << time;
                }
            });
        // The next run, as far as the store can tell: it never saw this path.
        const auto next = dir + "/next" + std::to_string(error);
        fs::rename(path, next);
        fs::rename(path + ".old", next + ".old");
        work([&](Job &job) { EXPECT_TRUE(open(next, Role::writer, job)); });
        EXPECT_EQ(fs::exists(next + ".old"), error == EIO);
        g_folder_sync = nullptr;
    }
}

// A stat() that fails does not say that a file is absent. At each of them, once or for one file.
TEST_F(SourceStoreBuilds, AFileThatMayBeThereIsNeitherDeletedNorReplaced)
{
    std::vector<State> states;
    const auto add = [&]
    {
        states.push_back(state_now());
        put_state({});
    };
    this_build(path, {4, 5, 6});
    this_build(path + ".old", {1, 2, 3});
    other_build(path + ".old2", 3, {5, 0, 0});
    add();
    other_build(path, 3, {4, 5, 6});
    add();
    other_build(path, 3, {4, 0, 0});
    this_build(path + ".old", {1, 2, 3});
    add();
    other_build(path + ".old", 3, {4, 5, 6});
    add();
    other_build(path, 3, {4, 0, 0});
    other_build(path + ".old", 4, {0, 5, 0});
    other_build(path + ".old2", 5, {0, 0, 6});
    other_build(path + ".old3", 6, {1, 0, 0});
    add();
    const auto run = [&](Role role, const Turns &before)
    {
        work(
            [&](Job &job)
            {
                if (const auto store = open(path, role, job); store && role == Role::writer)
                    (void)save(*store, job, Kind::live, numbered("new", 5));
            });
        g_stat = nullptr;
        for (int again = 0; again < 2; ++again)
        {
            const auto now = latest(state_now());
            for (std::size_t kind = 0; kind < now.size(); ++kind)
                EXPECT_GE(now[kind], before[kind]);
            work([&](Job &job) { (void)opening(path, role, job); });
        }
    };
    for (std::size_t at = 0; at < states.size(); ++at)
        for (const auto role : {Role::reader, Role::writer})
        {
            const auto before = latest(states[at]);
            for (const char *name : kNames)
                for (const char *ending : {"", "-journal"})
                {
                    SCOPED_TRACE(std::to_string(at) + name + ending);
                    put_state(states[at]);
                    g_stat = [&, file = path + name + ending](const std::string &asked)
                    { return asked == file ? EIO : 0; };
                    run(role, before);
                }
            int asked = 1;
            for (int fails = 1; asked >= fails && !HasFailure(); ++fails)
            {
                SCOPED_TRACE(std::to_string(at) + ", the one numbered " + std::to_string(fails));
                put_state(states[at]);
                asked = 0;
                g_stat = [&](const std::string &file)
                { return file.starts_with(path) && ++asked == fails ? EACCES : 0; };
                run(role, before);
            }
            if (HasFailure())
                return;
        }
    // Nor is the journal taken from a file that is there.
    first_list(numbered("film", 30));
    std::ofstream(path + "-journal") << "x";
    g_stat = [&](const std::string &asked) { return asked == path ? EIO : 0; };
    g_file_change = [&](const std::string &from, const std::string &) { ADD_FAILURE() << from; };
    {
        const io_vfs::Refusing refusing;
        io_vfs::Refusing::on_open = [](const std::string &) { return SQLITE_CANTOPEN; };
        for (const auto role : {Role::reader, Role::writer})
            work([&](Job &job) { EXPECT_EQ(opening(path, role, job), Opened::failed); });
    }
    g_stat = nullptr;
    g_file_change = nullptr;
}

// A drive that is full or won't write, lock or open says nothing of what a file holds.
TEST_F(SourceStoreBuilds, OnlyAFailedReadRetiresAFile)
{
    const io_vfs::Refusing refusing;
    for (const int error : {SQLITE_FULL, SQLITE_IOERR_WRITE, SQLITE_CANTOPEN, SQLITE_IOERR_FSTAT,
                            SQLITE_IOERR_LOCK, SQLITE_IOERR_ACCESS, SQLITE_IOERR_SHORT_READ,
                            SQLITE_IOERR_FSYNC, SQLITE_IOERR_READ, SQLITE_IOERR_CORRUPTFS})
        for (const bool refused : {true, false}) // the file; its journal's end
        {
            const bool read = error == SQLITE_IOERR_READ || error == SQLITE_IOERR_CORRUPTFS;
            SCOPED_TRACE(std::to_string(error) + (refused ? " file" : " journal"));
            io_vfs::Refusing::on_open = nullptr;
            put_state({});
            other_build(path, 90, {1, 0, 0});
            for (int at = 1; at <= 8; ++at)
                other_build(path + kNames[at], 2 + at, {70 + at, 0, 0});
            const auto before = state_now();
            io_vfs::Refusing::on_open = [&](const std::string &name)
            {
                return name.starts_with(path + ".old") && (refused || name.ends_with("-journal"))
                           ? error
                           : SQLITE_OK;
            };
            work(
                [&](Job &job)
                {
                    const auto opened = opening(path, Role::writer, job);
                    if (refused)
                        EXPECT_EQ(opened, read ? Opened::ok : Opened::no_place);
                });
            unsigned there = 0;
            const auto now = state_now();
            for (const auto &[ending, bytes] : before)
                there += now.contains(ending) && now.at(ending) == bytes;
            if (refused)
                EXPECT_EQ(now.contains(".unreadable1"), read);
            if (refused && !read)
                EXPECT_EQ(there, before.size());
            EXPECT_EQ(std::ranges::count_if(now, [](const auto &file)
                                            { return file.first.starts_with(".unreadable"); }),
                      refused && read ? 1 : 0);
        }
}

// The same where such a drive keeps a cut transaction in a file aside from being taken back.
TEST_F(SourceStoreBuilds, AFailedWriteToAFileAsideRetiresNothing)
{
    this_build(path, {40, 50, 60});
    for (int at = 1; at <= 6; ++at)
        other_build(path + kNames[at], 2 + at, {70 + at, 0, 0});
    State cut;
    work(
        [&](Job &)
        {
            const io_vfs::Scope io;
            io_vfs::before_write = [&](const std::string &file)
            {
                if (cut.empty() && file == path + ".old")
                    cut = state_now();
            };
            change(path + ".old", "UPDATE rows SET a=7");
        });
    ASSERT_TRUE(cut.contains(".old-journal"));
    for (const int error : {SQLITE_FULL, SQLITE_IOERR_WRITE, SQLITE_IOERR_FSYNC})
        for (const std::uint64_t from : {1, 2}) // the journal's sync; the page it holds
        {
            SCOPED_TRACE(std::to_string(error) + ' ' + std::to_string(from));
            put_state(cut);
            work(
                [&](Job &job)
                {
                    const io_vfs::Scope io;
                    io_vfs::fail_with = error;
                    io_vfs::fail_from = from;
                    (void)opening(path, Role::writer, job);
                    EXPECT_GE(io_vfs::counts.writes + io_vfs::counts.syncs, from);
                });
            const auto now = state_now();
            EXPECT_FALSE(now.contains(".unreadable1"));
            EXPECT_TRUE(now.contains(".old") && now.contains(".old-journal"));
            EXPECT_EQ(latest(now), latest(cut));
        }
}

// A list that is copied, or older than one shown before, covers nothing, at its save or later.
TEST_F(SourceStoreBuilds, ACopiedListIsNotTheLaterOne)
{
    const auto outdated = [&](Role role)
    {
        bool is = false;
        work([&](Job &job) { is = open(path, role, job)->info(job, Kind::live).outdated; });
        return is;
    };
    for (const auto &[origin, behind] :
         {std::pair(Origin::copied, false), std::pair(Origin::native, true),
          std::pair(Origin::verified, true)})
    {
        put_state({});
        other_build(path, 3, {4, 0, 0});
        const auto theirs = bytes_of(path);
        std::int64_t gen = 0;
        work(
            [&](Job &job)
            {
                const auto store = open(path, Role::writer, job);
                ASSERT_TRUE(store && save_noted(*store, job, Kind::live, origin, behind));
                const auto info = store->info(job, Kind::live);
                EXPECT_TRUE(info.outdated);
                gen = info.gen;
            });
        for (const auto role : {Role::writer, Role::reader})
            EXPECT_TRUE(outdated(role));
        EXPECT_EQ(bytes_of(path + ".old"), theirs);
        // Nor would another build delete this one: it may have come after theirs.
        EXPECT_EQ(number(path, "SELECT count(*) FROM kept a JOIN kept b ON b.list=-1-a.list AND "
                               "a.turn=b.turn WHERE a.list=0"),
                  1);
        work(
            [&](Job &job)
            {
                const auto store = open(path, Role::writer, job);
                ASSERT_TRUE(store->mark(job, Kind::live, gen, Origin::verified));
            });
        EXPECT_EQ(bytes_of(path + ".old"), theirs);
        const auto verified = state_now();
        // Rejected, theirs is back.
        work(
            [&](Job &job)
            {
                const auto store = open(path, Role::writer, job);
                ASSERT_TRUE(store->mark(job, Kind::live, gen, Origin::rejected));
            });
        EXPECT_EQ(bytes_of(path), theirs);
        put_state(verified);
        work(
            [&](Job &job)
            {
                const auto store = open(path, Role::writer, job);
                ASSERT_TRUE(save(*store, job, Kind::live, numbered("new", 5)));
                EXPECT_FALSE(store->info(job, Kind::live).outdated);
            });
        EXPECT_FALSE(fs::exists(path + ".old"));
        EXPECT_GT(number(path, "SELECT turn FROM kept WHERE list=0"), 4);
    }
}

// A marked list aside may be later than one with a higher turn, until one is saved beside it.
TEST_F(SourceStoreBuilds, AListInDoubtMayBeTheLaterOne)
{
    this_build(path, {14, 0, 0});
    other_build(path + ".old", 3, {4, 5, 0});
    change(path + ".old", "INSERT INTO kept VALUES(-1,4)");
    const auto outdated = [&]
    {
        bool is = false;
        work([&](Job &job) { is = open(path, Role::reader, job)->info(job, Kind::live).outdated; });
        return is;
    };
    EXPECT_TRUE(outdated());
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            ASSERT_TRUE(save(*store, job, Kind::live, numbered("new", 5)));
            EXPECT_FALSE(store->info(job, Kind::live).outdated);
        });
    EXPECT_TRUE(fs::exists(path + ".old")); // for its films
    EXPECT_FALSE(outdated());               // no refresh at every start
    change(path + ".old", "UPDATE kept SET turn=8 WHERE list IN(0,-1)");
    EXPECT_TRUE(outdated());
}

// With all places taken one goes for the file in the store's, and only one that is passed for
// certain.
TEST_F(SourceStoreBuilds, OnlyAPassedFileGoesForWantOfRoom)
{
    struct File
    {
        Turns turns;
        bool marked = false;
        const char *change = nullptr;
    };
    struct Case
    {
        const char *name;
        Turns here; // in the file's place
        std::vector<File> asides;
        int goes;                     // by place; 0: none
        const char *change = nullptr; // of the one in the place
    };
    const File only{{0, 0, 9}, true};
    const Case cases[] = {
        {"a place left", {1, 0, 0}, {{{1, 0, 0}}, {{2, 0, 0}}, {{9, 0, 0}}}, 0},
        {"the first of the passed",
         {1, 0, 0},
         {{{9, 0, 0}}, {{5, 0, 0}}, {{4, 0, 0}}, {{6, 0, 0}}, only, only, only, only},
         3},
        {"passed by the one in place",
         {8, 0, 0},
         {{{0, 1, 0}}, {{7, 0, 0}}, only, only, only, only, only, only},
         2},
        {"its only series",
         {1, 0, 0},
         {{{9, 0, 0}}, {{5, 0, 3}}, {{0, 5, 0}}, only, only, only, only, only},
         0},
        {"one this build doesn't know",
         {1, 0, 0},
         {{{9, 0, 0}},
          {{5, 0, 0}, false, "INSERT INTO kept VALUES(7,1)"},
          only,
          only,
          only,
          only,
          only,
          only},
         0},
        {"another program's before the passed",
         {1, 0, 0},
         {{{9, 0, 0}},
          {{5, 0, 0}},
          {{9, 0, 0}, false, "PRAGMA application_id=7"},
          only,
          only,
          only,
          only,
          only},
         3},
        {"marked itself",
         {1, 0, 0},
         {{{9, 0, 0}}, {{5, 0, 0}, true}, only, only, only, only, only, only},
         0},
        {"passed by a marked one",
         {1, 0, 0},
         {{{9, 0, 0}, true}, {{5, 0, 0}}, only, only, only, only, only, only},
         0},
        {"passed by a damaged one, which stays too",
         {1, 0, 0},
         {{{9, 0, 0}, false, "PRAGMA user_version=2"},
          {{5, 0, 0}},
          only,
          only,
          only,
          only,
          only,
          only},
         0},
        {"passed by another program's in the place",
         {8, 0, 0},
         {{{7, 0, 0}}, only, only, only, only, only, only, only},
         0,
         "PRAGMA application_id=7"},
    };
    for (const auto &c : cases)
    {
        SCOPED_TRACE(c.name);
        put_state({});
        other_build(path, 20, c.here);
        if (c.change)
            change(path, c.change);
        for (std::size_t at = 0; at < c.asides.size(); ++at)
        {
            const auto &file = c.asides[at];
            const auto name = path + kNames[at + 1];
            other_build(name, static_cast<int>(3 + at), file.turns);
            if (file.change)
                change(name, file.change);
            for (std::size_t kind = 0; file.marked && kind < file.turns.size(); ++kind)
                if (file.turns[kind] != 0)
                    change(name, "INSERT INTO kept VALUES(" + std::to_string(-1 - int(kind)) + "," +
                                     std::to_string(file.turns[kind]) + ")");
        }
        const auto before = state_now();
        const bool full = c.asides.size() == 8;
        // Nothing for a file that could not be moved then.
        g_folder_sync = [] { return EIO; };
        work([&](Job &job) { EXPECT_NE(opening(path, Role::writer, job), Opened::ok); });
        g_folder_sync = nullptr;
        EXPECT_EQ(state_now(), before);
        work(
            [&](Job &job)
            {
                EXPECT_EQ(opening(path, Role::writer, job),
                          full && c.goes == 0 ? Opened::no_place : Opened::ok);
            });
        const auto now = state_now();
        for (std::size_t at = 0; at <= c.asides.size(); ++at)
            EXPECT_EQ(std::ranges::any_of(now, [&](const auto &file)
                                          { return file.second == before.at(kNames[at]); }),
                      at == 0 || static_cast<int>(at) != c.goes)
                << at;
    }
}

// Where a folder can't be synced, a file put into its place in this run may not be there for good.
TEST_F(SourceStoreBuilds, AFileJustMovedPassesNone)
{
    for (const int error : {0, EINVAL})
    {
        SCOPED_TRACE(error);
        put_state({});
        path = dir + "/moved" + std::to_string(error);
        other_build(path, 20, {8, 0, 0});
        other_build(path + ".old", 3, {7, 0, 0});
        for (int at = 2; at <= 7; ++at)
            this_build(path + kNames[at], {0, 1, 0});
        for (int at = 2; at <= 7; ++at)
            change(path + kNames[at], "DROP TABLE kept;PRAGMA user_version=1");
        g_folder_sync = [&] { return error; };
        // Aside for a writer that saves nothing, and back.
        work([&](Job &job) { EXPECT_EQ(opening(path, Role::writer, job), Opened::ok); });
        this_build(path + ".old8", {0, 1, 0});
        change(path + ".old8", "DROP TABLE kept;PRAGMA user_version=1");
        const auto before = state_now();
        ASSERT_EQ(before.size(), 9u);
        work(
            [&](Job &job) {
                EXPECT_EQ(opening(path, Role::writer, job),
                          error == 0 ? Opened::ok : Opened::no_place);
            });
        EXPECT_EQ(state_now().size(), error == 0 ? 8u : 9u);
        g_folder_sync = nullptr;
    }
}

// One that can't tell its lists may be the only copy. With no place left for another, removing them
// all is the way out.
TEST_F(SourceStoreBuilds, FilesThatCannotTellStay)
{
    for (const int asides : {5, 8})
    {
        put_state({});
        this_build(path, {40, 50, 60});
        for (int at = 1; at <= asides; ++at)
        {
            this_build(path + kNames[at], {0, 1, 0});
            change(path + kNames[at], "DROP TABLE kept;PRAGMA user_version=1");
        }
        const auto before = state_now();
        work(
            [&](Job &job)
            {
                const auto store = open(path, Role::writer, job);
                ASSERT_TRUE(store && save(*store, job, Kind::live, numbered("new", 5)));
            });
        for (int at = 1; at <= asides; ++at)
            EXPECT_EQ(bytes_of(path + kNames[at]), before.at(kNames[at]));
        other_build(path, 3, {1, 0, 0});
        work(
            [&](Job &job)
            {
                EXPECT_EQ(opening(path, Role::writer, job),
                          asides == 8 ? Opened::no_place : Opened::ok);
                EXPECT_TRUE(SourceStore::remove(path, job));
                EXPECT_EQ(opening(path, Role::writer, job), Opened::ok);
            });
    }
}

// ---- one login after another ----
TEST_F(SourceStoreBuilds, TheLoginSavedFirstGoesForWantOfRoom)
{
    const auto sources = [&](const std::string &file)
    {
        std::multiset<std::int64_t> all;
        for (const char *name : kNames)
            if (fs::exists(file + name))
                all.insert(number(file + name, "SELECT value FROM meta WHERE key='source_fp'"));
        return all;
    };
    const auto save_as = [&](const std::string &file, std::int64_t source, Job &job)
    {
        auto why = Opened::ok;
        const auto store =
            SourceStore::open(file, static_cast<std::uint64_t>(source), Role::writer, job, &why);
        if (store) // copied: no reason for others to go
            EXPECT_TRUE(save_noted(*store, job, Kind::live, Origin::copied, false));
        return why;
    };
    for (const int error : {0, EINVAL}) // a folder that can't be synced
    {
        SCOPED_TRACE(error);
        put_state({});
        g_folder_sync = [&] { return error; };
        work(
            [&](Job &job)
            {
                std::multiset<std::int64_t> last;
                for (std::int64_t source = 1; source <= 14; ++source)
                {
                    const bool fits = error == 0 || source <= 9;
                    EXPECT_EQ(save_as(path, source, job), fits ? Opened::ok : Opened::no_place);
                    if (!fits)
                        continue;
                    last.insert(source);
                    if (last.size() > 9)
                        last.erase(last.begin());
                    EXPECT_EQ(sources(path), last);
                }
                // An earlier login typed again finds its list, and nothing goes for that.
                for (const auto source : last)
                    for (const auto role : {Role::reader, Role::writer})
                    {
                        EXPECT_EQ(opening(path, role, job, static_cast<std::uint64_t>(source)),
                                  Opened::ok);
                        EXPECT_EQ(sources(path), last);
                    }
                // The next run, as far as the store can tell: it never saw this path.
                const auto next = dir + "/next" + std::to_string(error);
                for (const char *name : kNames)
                    if (fs::exists(path + name))
                        fs::rename(path + name, next + name);
                for (std::int64_t source = 21; source <= 23; ++source)
                {
                    EXPECT_EQ(save_as(next, source, job), Opened::ok);
                    last.erase(last.begin());
                    last.insert(source);
                    EXPECT_EQ(sources(next), last);
                }
            });
        g_folder_sync = nullptr;
    }
}

// What was found wrong with one login's file says nothing of the other's, whoever is in the place.
TEST_F(SourceStoreBuilds, ADoubtGoesWithItsFile)
{
    work(
        [&](Job &job)
        {
            {
                const auto store = open(path, Role::writer, job);
                ASSERT_TRUE(save(*store, job, Kind::live, numbered("mine", 300)));
            }
            const auto mine = bytes_of(path);
            {
                const auto store = SourceStore::open(path, 5, Role::writer, job);
                ASSERT_TRUE(store && save_noted(*store, job, Kind::live, Origin::copied, false));
            }
            change(path, "PRAGMA writable_schema=1;UPDATE sqlite_master SET "
                         "sql=replace(sql,'PRIMARY KEY(gen,pos))','PRIMARY KEY(gen,pos DESC))') "
                         "WHERE name='channel'");
            const auto theirs = bytes_of(path);
            {
                const auto store = SourceStore::open(path, 5, Role::reader, job);
                ASSERT_TRUE(store);
                EXPECT_EQ(store->channels(job, {}).state, Read::failed);
            }
            EXPECT_EQ(opening(path, Role::writer, job), Opened::ok);
            EXPECT_EQ(bytes_of(path), mine);
            EXPECT_EQ(bytes_of(path + ".old2"), theirs);
            EXPECT_FALSE(fs::exists(path + ".bad"));
            // It is still known of the other.
            EXPECT_EQ(opening(path, Role::writer, job, 5), Opened::ok);
            EXPECT_EQ(bytes_of(path + ".bad"), theirs);
        });
}

// A swap that stops half way leaves no new file in the place of this build's list.
TEST_F(SourceStoreBuilds, AListThatCannotBeMovedBackIsNotHidden)
{
    this_build(path + ".old", {4, 5, 6});
    const auto mine = bytes_of(path + ".old");
    bool busy = false;
    for (const bool theirs : {true, false})
        for (const auto role : {Role::reader, Role::writer})
            for (const int lasts : {1, 100})
                for (int at = 1; at <= 8; ++at)
                {
                    SCOPED_TRACE(std::to_string(theirs) + std::to_string(int(role)) + ' ' +
                                 std::to_string(at) + ' ' + std::to_string(lasts));
                    put_state({{".old", mine}});
                    if (theirs)
                        other_build(path, 3, {9, 9, 9});
                    int asked = 0;
                    g_folder_sync = [&] { return ++asked >= at && asked < at + lasts ? EIO : 0; };
                    work(
                        [&](Job &job)
                        {
                            const auto why = opening(path, role, job);
                            const auto now = state_now();
                            if (why == Opened::busy)
                            {
                                busy = true;
                                EXPECT_NE(now.contains("") ? now.at("") : "", mine);
                            }
                            else if (why == Opened::ok)
                                EXPECT_EQ(now.contains("") ? now.at("") : "", mine);
                            EXPECT_TRUE(std::ranges::any_of(now, [&](const auto &file)
                                                            { return file.second == mine; }));
                            g_folder_sync = nullptr;
                            EXPECT_EQ(opening(path, role, job), Opened::ok);
                            EXPECT_EQ(bytes_of(path), mine);
                        });
                }
    EXPECT_TRUE(busy);
}

// Nine logins, and the fifth typed again as the drive fails: no new file takes the place of the one
// that can't be moved back, or none could change places any more.
TEST_F(SourceStoreBuilds, NoNewFileIsMadeBesideNineAside)
{
    const auto save_as = [&](std::uint64_t source, Job &job)
    {
        auto why = Opened::ok;
        const auto store = SourceStore::open(path, source, Role::writer, job, &why);
        if (store)
            EXPECT_TRUE(save_noted(*store, job, Kind::live, Origin::copied, false));
        return why;
    };
    put_state({});
    work(
        [&](Job &job)
        {
            for (std::uint64_t source = 1; source <= 9; ++source)
                ASSERT_EQ(save_as(source, job), Opened::ok);
        });
    const auto nine = state_now();
    ASSERT_EQ(nine.size(), 9u);
    int refused = 0;
    for (int first = 1; first <= 10; ++first)
        for (int second = 1; second <= 6; ++second)
        {
            SCOPED_TRACE(std::to_string(first) + ' ' + std::to_string(second));
            put_state(nine);
            work(
                [&](Job &job)
                {
                    int asked = 0;
                    g_folder_sync = [&] { return ++asked >= first ? EIO : 0; };
                    (void)opening(path, Role::reader, job, 5);
                    asked = 0;
                    g_folder_sync = [&] { return ++asked <= second ? EIO : 0; };
                    const auto why = save_as(20, job);
                    if (why == Opened::busy)
                    {
                        ++refused;
                        EXPECT_EQ(state_now().size(), 9u);
                    }
                    g_folder_sync = nullptr;
                    for (const auto role : {Role::reader, Role::writer})
                        EXPECT_EQ(opening(path, role, job, 5), Opened::ok);
                    EXPECT_EQ(save_as(21, job), Opened::ok);
                });
        }
    EXPECT_GT(refused, 0);
}

// Only a power cut leaves nine beside one in the place. This build's own is reached all the same.
TEST_F(SourceStoreBuilds, OneOfNineAsideComesBack)
{
    for (const auto role : {Role::reader, Role::writer})
        for (const bool passed : {true, false})
        {
            put_state({});
            other_build(path, 20, {1, 0, 0});
            this_build(path + ".old", {4, 5, 6});
            const auto mine = bytes_of(path + ".old");
            for (int at = 2; at <= 9; ++at)
            {
                this_build(path + kNames[at], {0, 1, 0});
                change(path + kNames[at], "DROP TABLE kept;PRAGMA user_version=1");
            }
            if (passed)
                other_build(path + ".old4", 3, {2, 0, 0});
            const auto before = state_now();
            ASSERT_EQ(before.size(), 10u);
            work([&](Job &job)
                 { EXPECT_EQ(opening(path, role, job), passed ? Opened::ok : Opened::busy); });
            if (passed)
                EXPECT_EQ(bytes_of(path), mine);
            else
                EXPECT_EQ(state_now(), before);
            // A writer finds the one from the place covered.
            EXPECT_EQ(state_now().size(), !passed ? 10u : role == Role::reader ? 9u : 8u);
        }
}

// A header that says "just made" is not believed over lists that are there.
TEST_F(SourceStoreBuilds, AFileWithListsIsNeverACutOne)
{
    for (const bool aside : {false, true})
        for (const auto role : {Role::reader, Role::writer})
        {
            put_state({});
            this_build(path, {4, 5, 6});
            auto bytes = bytes_of(path);
            std::fill_n(bytes.begin() + 40, 4, '\0'); // the schema's number
            put_state({{aside ? ".old" : "", bytes}});
            if (aside)
                other_build(path, 3, {9, 0, 0});
            else
                other_build(path + ".old", 3, {9, 0, 0});
            work([&](Job &job) { EXPECT_EQ(opening(path, role, job), Opened::ok); });
            EXPECT_EQ(bytes_of(path), bytes);
            EXPECT_TRUE(fs::exists(path + (aside ? ".old2" : ".old")));
        }
}

// Nothing is said of a file aside by a list that may itself not be the later one.
TEST_F(SourceStoreBuilds, AListInDoubtCoversNoneAside)
{
    for (const bool marked : {true, false})
    {
        put_state({});
        this_build(path, {50, 0, 0});
        if (marked)
            change(path, "INSERT INTO kept VALUES(-1,50)");
        other_build(path + ".old", 3, {4, 0, 0});
        work([&](Job &job) { EXPECT_EQ(opening(path, Role::writer, job), Opened::ok); });
        EXPECT_EQ(fs::exists(path + ".old"), marked);
    }
}

// Not there as a place was looked for, and there as it is to be used.
TEST_F(SourceStoreBuilds, AFileIsNeverRenamedOver)
{
    int asked = 1;
    for (int missed = 1; asked >= missed && !HasFailure(); ++missed)
    {
        SCOPED_TRACE(missed);
        put_state({});
        other_build(path, 3, {0, 8, 0});
        other_build(path + ".old", 4, {7, 0, 0});
        const auto before = latest(state_now());
        asked = 0;
        g_stat = [&](const std::string &file)
        { return file == path + ".old" && ++asked == missed ? ENOENT : 0; };
        work([&](Job &job) { (void)opening(path, Role::writer, job); });
        g_stat = nullptr;
        EXPECT_EQ(latest(state_now()), before);
    }
    EXPECT_GT(asked, 1);
}

// Before a list is saved nothing goes, however many files there are.
TEST_F(SourceStoreBuilds, NoFileGoesBeforeASaveThoughAllPlacesAreTaken)
{
    const Turns series{0, 0, 7};
    const std::vector<std::pair<Turns, bool>> cases[] = {
        {{{1, 0, 0}, true}, {{2, 0, 0}, true}, {{100, 0, 0}, false}},
        {{{1, 0, 0}, true}, {{2, 0, 0}, true}, {{0, 50, 0}, false}},
        {{{1, 0, 0}, true}, {{2, 0, 0}, true}, {{100, 0, 0}, true}},
    };
    for (const auto &asides : cases)
        for (const std::size_t most : {std::size_t{3}, std::size_t{8}})
        {
            put_state({});
            other_build(path, 3, series);
            for (std::size_t at = 0; at < most; ++at)
            {
                const auto &[turns, marked] = asides[at % asides.size()];
                other_build(path + kNames[at + 1], static_cast<int>(4 + at), turns);
                if (marked)
                    change(path + kNames[at + 1],
                           "INSERT INTO kept VALUES(-1," + std::to_string(turns[0]) + ")");
            }
            const auto before = state_now();
            work(
                [&](Job &job)
                {
                    // With no place left there is no new file either.
                    EXPECT_EQ(opening(path, Role::writer, job),
                              most == 8 ? Opened::no_place : Opened::ok);
                    const io_vfs::Scope io;
                    if (const auto store = open(path, Role::writer, job))
                    {
                        io_vfs::fail_from = io_vfs::counts.writes + io_vfs::counts.syncs + 5;
                        EXPECT_FALSE(save(*store, job, Kind::live, numbered("new", 5)));
                        io_vfs::fail_from = 0;
                    }
                });
            const auto now = state_now();
            EXPECT_EQ(now.size(), before.size());
            for (const auto &[ending, bytes] : before) // by some name
                EXPECT_TRUE(std::ranges::any_of(now, [&](const auto &file)
                                                { return file.second == bytes; }))
                    << ending;
        }
}

// Out of handles is out of memory: it passes, and no file is worse for it.
TEST_F(SourceStoreBuilds, WithoutHandlesNoFileIsMoved)
{
    struct rlimit before = {};
    ASSERT_EQ(getrlimit(RLIMIT_NOFILE, &before), 0);
    bool waited = false;
    for (const std::size_t asides : {std::size_t{1}, std::size_t{3}, std::size_t{7}})
        for (const bool place : {false, true})
            for (std::size_t left = 0; left < 9; ++left)
            {
                SCOPED_TRACE(std::to_string(asides) + (place ? " and one, " : ", ") +
                             std::to_string(left));
                put_state({});
                for (std::size_t at = 1; at <= asides; ++at)
                    other_build(path + kNames[at], static_cast<int>(3 + at), {1, 2, 3});
                if (place)
                    other_build(path, 3, {4, 5, 6});
                const auto files = state_now();
                auto opened = Opened::ok;
                bool saved = false;
                work(
                    [&](Job &job)
                    {
                        std::vector<int> taken;
                        auto few = before;
                        few.rlim_cur = 400;
                        ASSERT_EQ(setrlimit(RLIMIT_NOFILE, &few), 0);
                        for (int file; (file = ::open("/dev/null", O_RDONLY | O_CLOEXEC)) >= 0;)
                            taken.push_back(file);
                        for (std::size_t at = 0; at < left; ++at)
                        {
                            ::close(taken.back());
                            taken.pop_back();
                        }
                        {
                            const auto store =
                                SourceStore::open(path, kSource, Role::writer, job, &opened);
                            saved = store && save(*store, job, Kind::live, numbered("new", 5));
                        }
                        for (const int file : taken)
                            ::close(file);
                        ASSERT_EQ(setrlimit(RLIMIT_NOFILE, &before), 0);
                    });
                const auto now = state_now();
                waited |= opened == Opened::memory;
                EXPECT_TRUE(opened == Opened::ok || opened == Opened::memory ||
                            opened == Opened::failed)
                    << static_cast<int>(opened);
                if (left == 0)
                    EXPECT_EQ(opened, Opened::memory);
                EXPECT_FALSE(now.contains(".unreadable1"));
                if (!saved) // each is there, by some name
                    for (const auto &[ending, bytes] : files)
                        EXPECT_TRUE(std::ranges::any_of(now, [&](const auto &file)
                                                        { return file.second == bytes; }))
                            << ending;
                const auto held_before = latest(files), held_now = latest(now);
                for (std::size_t kind = 0; kind < held_now.size(); ++kind)
                    EXPECT_GE(held_now[kind], held_before[kind]);
            }
    EXPECT_TRUE(waited);
}

// Another source's list is no list here, but it is there if its login is typed again, until one of
// this source is saved. So is a file of another program.
TEST_F(SourceStoreBuilds, AnotherSourcesFileStaysUntilAListIsSaved)
{
    const auto rows = numbered("new", 20);
    for (const bool program : {false, true})
    {
        SCOPED_TRACE(program);
        put_state({});
        this_build(path, {40, 50, 60});
        if (program)
            change(path, "PRAGMA application_id=7;DROP TABLE kept");
        else
            change(path, "UPDATE meta SET value=5 WHERE key='source_fp'");
        const auto other = bytes_of(path);
        work(
            [&](Job &job)
            {
                EXPECT_NE(opening(path, Role::reader, job), Opened::ok);
                {
                    const io_vfs::Scope io;
                    const auto store = open(path, Role::writer, job);
                    ASSERT_TRUE(store);
                    EXPECT_EQ(bytes_of(path + ".old"), other);
                    EXPECT_EQ(store->info(job, Kind::live).state, Read::none);
                    io_vfs::fail_from = io_vfs::counts.writes + io_vfs::counts.syncs + 5;
                    EXPECT_FALSE(save(*store, job, Kind::live, rows));
                    io_vfs::fail_from = 0;
                }
                EXPECT_EQ(bytes_of(path), other); // no save has gone through
                if (!program)
                    EXPECT_EQ(opening(path, Role::reader, job, 5), Opened::ok);
                {
                    const auto store = open(path, Role::writer, job);
                    ASSERT_TRUE(save_noted(*store, job, Kind::live, Origin::copied, false));
                    EXPECT_EQ(bytes_of(path + ".old"), other);
                    EXPECT_FALSE(store->info(job, Kind::live).outdated);
                    EXPECT_EQ(number(path, "SELECT turn FROM kept WHERE list=0"), 1);
                }
                if (!program) // typed again: both are there
                {
                    const auto mine = bytes_of(path);
                    EXPECT_EQ(opening(path, Role::reader, job, 5), Opened::ok);
                    EXPECT_EQ(bytes_of(path), other);
                    EXPECT_EQ(opening(path, Role::reader, job), Opened::ok);
                    EXPECT_EQ(bytes_of(path), mine);
                }
                const auto store = open(path, Role::writer, job);
                ASSERT_TRUE(save(*store, job, Kind::live, rows));
                EXPECT_FALSE(fs::exists(path + ".old"));
            });
    }
}

// Memory that is short at any read is said to be, by a reader and by a writer.
TEST_F(SourceStoreBuilds, ShortMemoryIsNeverAnotherError)
{
    other_build(path, 3, {4, 0, 0});
    other_build(path + ".old", 4, {1, 2, 3});
    const auto theirs = state_now();
    this_build(path, {4, 5, 6});
    const auto ours = state_now();
    for (const auto &state : {theirs, ours})
        for (const auto role : {Role::reader, Role::writer})
            for (std::uint64_t at = 1; at < 40; ++at)
            {
                put_state(state);
                work(
                    [&](Job &job)
                    {
                        const io_vfs::Scope io;
                        io_vfs::fail_with = SQLITE_IOERR_NOMEM;
                        io_vfs::fail_read_from = at;
                        const auto opened = opening(path, role, job);
                        if (io_vfs::counts.reads >= at && opened != Opened::ok)
                            EXPECT_EQ(opened, Opened::memory) << at;
                    });
            }
    // As a damaged file's first page is read once more, too.
    change(path, "UPDATE meta SET value=0 WHERE key='clean'");
    auto bytes = bytes_of(path);
    std::fill(bytes.end() - 3 * 8192, bytes.end(), 'z');
    std::ofstream(path, std::ios::binary) << bytes;
    fs::remove(path + ".old");
    std::set<Opened> seen;
    bool reached = true;
    for (std::uint64_t at = 1; reached; ++at)
        work(
            [&](Job &job)
            {
                const io_vfs::Scope io;
                io_vfs::fail_with = SQLITE_IOERR_NOMEM;
                io_vfs::fail_once = true;
                io_vfs::fail_read_from = at;
                seen.insert(opening(path, Role::reader, job));
                reached = io_vfs::counts.reads >= at;
            });
    EXPECT_EQ(seen, (std::set{Opened::damaged, Opened::memory}));
}

// Each read fails, once or from then on, or memory for it: the files stay, or the next open puts
// them right.
TEST_F(SourceStoreBuilds, NoFaultLosesTheLatestOfAnyList)
{
    other_build(path + ".old", 3, {4, 5, 6});
    work([&](Job &job) { EXPECT_TRUE(open(path + "x", Role::writer, job)); });
    fs::rename(path + "x", path);
    const auto cut = state_now();
    put_state({});
    this_build(path + ".old", {1, 2, 3});
    other_build(path, 3, {4, 0, 0});
    const auto later = state_now();
    this_build(path, {4, 5, 6}); // over one of its own
    const auto own = state_now();
    other_build(path, 3, {0, 5, 0});
    for (int at = 2; at < 4; ++at)
        other_build(path + kNames[at], 2 + at, {at == 2 ? 9 : 0, 0, at == 3 ? 9 : 0});
    const auto taken = state_now();
    for (const auto &state : {cut, later, own, taken})
        for (const auto role : {Role::reader, Role::writer})
            for (const int code : {SQLITE_IOERR_READ, SQLITE_IOERR_NOMEM, SQLITE_BUSY})
                for (const bool once : {true, false})
                    for (std::uint64_t at = 1;; ++at)
                    {
                        SCOPED_TRACE(std::to_string(code) + (once ? " once " : " from ") +
                                     std::to_string(at));
                        put_state(state);
                        const auto before = latest(state);
                        bool reached = false;
                        work(
                            [&](Job &job)
                            {
                                const io_vfs::Scope io;
                                io_vfs::fail_with = code;
                                io_vfs::fail_once = once;
                                io_vfs::fail_read_from = at;
                                (void)opening(path, role, job);
                                reached = io_vfs::counts.reads >= at;
                            });
                        EXPECT_EQ(latest(state_now()), before);
                        work([&](Job &job) { (void)opening(path, Role::reader, job); });
                        const auto now = state_now();
                        EXPECT_EQ(latest(now), before);
                        EXPECT_NE(latest_of(held(now).front().second), 0);
                        if (state == own)
                            EXPECT_EQ(held(now).front().second, before);
                        EXPECT_FALSE(now.contains(".bad"));
                        if (HasFailure())
                            return;
                        if (!reached || (code == SQLITE_BUSY && at > 12)) // it is waited for
                            break;
                    }
}

// No next open is needed for that.
TEST_F(SourceStoreBuilds, AnOpenThatFailsPutsTheFileBack)
{
    unsigned failed = 0;
    for (std::uint64_t at = 1; at < 12; ++at)
    {
        put_state({});
        other_build(path, 3, {4, 5, 6});
        const auto theirs = state_now();
        work(
            [&](Job &job)
            {
                const io_vfs::Scope io;
                io_vfs::fail_from = at;
                if (opening(path, Role::writer, job) == Opened::ok)
                    return;
                ++failed;
                EXPECT_EQ(state_now(), theirs) << at;
            });
    }
    EXPECT_GT(failed, 3u);
}

// An aside on a bad part of the drive keeps no save from working.
TEST_F(SourceStoreBuilds, AnAsideThatCannotBeReadKeepsNoSaveFromWorking)
{
    const auto rows = numbered("new", 20);
    for (const int asides : {1, 3})
    {
        put_state({});
        for (int at = 1; at <= asides; ++at)
            other_build(path + kNames[at], 4 + at, {1, 2, 3});
        other_build(path, 3, {4, 5, 6});
        work(
            [&](Job &job)
            {
                for (int start = 0; start < 3; ++start)
                {
                    const io_vfs::Scope io;
                    io_vfs::unreadable = ".old";
                    const auto store = open(path, Role::writer, job);
                    ASSERT_TRUE(store) << start;
                    EXPECT_TRUE(save(*store, job, Kind::live, rows));
                }
            });
        // The other build's film lists are still the only ones.
        const auto all = state_now();
        EXPECT_EQ(latest(all)[1], 5);
        EXPECT_EQ(latest(all)[2], 6);
        EXPECT_FALSE(all.contains(".unreadable1")); // there is room
    }
    // Memory that is short moves nothing.
    put_state({});
    for (int at = 1; at <= 3; ++at)
        other_build(path + kNames[at], 4 + at, {at, 10 - at, 0});
    other_build(path, 3, {4, 5, 6});
    const auto before = state_now();
    work(
        [&](Job &job)
        {
            const io_vfs::Scope io;
            io_vfs::unreadable = ".old";
            io_vfs::fail_with = SQLITE_IOERR_NOMEM;
            EXPECT_EQ(opening(path, Role::writer, job), Opened::memory);
        });
    EXPECT_EQ(state_now(), before);
}

// Whatever can't be read of a file aside as a list is saved: the new one's turn is the later one.
TEST_F(SourceStoreBuilds, ASaveIsLaterThanAFileThatCannotBeReadNow)
{
    const std::int64_t far = std::int64_t{1} << 33; // it was seen at the open
    const auto saves = [&](std::uint64_t at, int code, bool once, bool *reached)
    {
        put_state({});
        other_build(path, 3, {40, 50, far});
        bool saved = false;
        work(
            [&](Job &job)
            {
                const io_vfs::Scope io;
                const auto store = open(path, Role::writer, job);
                ASSERT_TRUE(store);
                auto writer = store->write(Kind::live, 7, job);
                ASSERT_TRUE(writer);
                std::vector<ChannelIn> rows(1);
                rows[0].id = "later";
                rows[0].name = "Later";
                ASSERT_TRUE(writer->stage(rows));
                while (writer->order_chunk() == SourceStore::Writer::Step::more)
                    ;
                io_vfs::counts.reads = 0;
                if (at == 0)
                    io_vfs::unreadable = ".old";
                io_vfs::fail_with = code;
                io_vfs::fail_once = once;
                io_vfs::fail_read_from = at;
                saved = writer->flip();
                *reached = io_vfs::counts.reads >= at;
            });
        return saved;
    };
    bool reached = true;
    for (const int code : {SQLITE_IOERR_READ, SQLITE_IOERR_NOMEM, SQLITE_BUSY})
    {
        ASSERT_TRUE(saves(0, code, false, &reached));
        EXPECT_GT(number(path, "SELECT turn FROM kept WHERE list=0"), far) << code;
        for (const bool once : {true, false})
            for (std::uint64_t at = 1; at < 40; ++at)
                if (saves(at, code, once, &reached))
                {
                    EXPECT_GT(number(path, "SELECT turn FROM kept WHERE list=0"), far)
                        << code << ' ' << once << ' ' << at;
                    if (!reached || (code == SQLITE_BUSY && at > 5)) // it is waited for
                        break;
                }
    }
    // Never seen, again and again, and then as before.
    put_state({});
    this_build(path, {1, 0, 0});
    other_build(path + ".old", 3, {40, 50, 60});
    work(
        [&](Job &job)
        {
            std::int64_t last = 60;
            for (int time = 0; time < 5; ++time)
            {
                const io_vfs::Scope io;
                if (time < 4)
                    io_vfs::unreadable = ".old";
                const auto store = open(path, Role::writer, job);
                ASSERT_TRUE(store && save(*store, job, Kind::live, numbered("new", 5)));
                const auto turn = number(path, "SELECT turn FROM kept WHERE list=0");
                EXPECT_GT(turn, last);
                if (time == 4)
                    EXPECT_EQ(turn, last + 1);
                last = turn;
            }
        });
    EXPECT_EQ(latest(state_now())[1], 50);
}

// One seen by any store of the app's run counts, though that store is long closed.
TEST_F(SourceStoreBuilds, ATurnSeenOnceIsRememberedForTheRun)
{
    const std::int64_t far = std::int64_t{1} << 40;
    this_build(path, {1, 0, 0});
    other_build(path + ".old", 3, {far, 0, 0});
    work([&](Job &job) { EXPECT_TRUE(open(path, Role::reader, job)); });
    work(
        [&](Job &job)
        {
            const io_vfs::Scope io;
            io_vfs::unreadable = ".old";
            const auto store = open(path, Role::writer, job);
            ASSERT_TRUE(store && save(*store, job, Kind::live, numbered("new", 5)));
        });
    EXPECT_GT(number(path, "SELECT turn FROM kept WHERE list=0"), far);
}

// A list saved while another file could not be read may be the later one, whatever its turn.
TEST_F(SourceStoreBuilds, AFileThatMayHaveALaterListIsNotDeleted)
{
    // The mark is made by such a save, and goes with the next one that sees all.
    this_build(path, {1, 2, 3});
    other_build(path + ".old", 3, {7, 8, 9});
    for (const bool seen : {false, true})
    {
        work(
            [&](Job &job)
            {
                const io_vfs::Scope io;
                if (!seen)
                    io_vfs::unreadable = ".old";
                const auto store = open(path, Role::writer, job);
                ASSERT_TRUE(store && save(*store, job, Kind::live, numbered("new", 5)));
            });
        EXPECT_EQ(number(path, "SELECT count(*) FROM kept WHERE list<0"), seen ? 0 : 1);
        EXPECT_EQ(number(path, "SELECT count(*) FROM kept a JOIN kept b ON b.list=-1-a.list AND "
                               "a.turn=b.turn WHERE a.list=0"),
                  seen ? 0 : 1);
    }
    const auto saves = [&](Kind kind)
    {
        work(
            [&](Job &job)
            {
                const auto store = open(path, Role::writer, job);
                ASSERT_TRUE(store && save(*store, job, kind, numbered("new", 5)));
            });
    };
    for (const std::int64_t mark : {4, 3}) // of its live list's turn; of one before it
    {
        SCOPED_TRACE(mark);
        put_state({});
        this_build(path, {14, 15, 0});
        other_build(path + ".old", 3, {4, 5, 0});
        change(path + ".old", "INSERT INTO kept VALUES(-1," + std::to_string(mark) + ")");
        work([&](Job &job) { EXPECT_TRUE(open(path, Role::writer, job)); });
        EXPECT_EQ(fs::exists(path + ".old"), mark == 4);
        if (mark != 4)
            continue;
        saves(Kind::movies);
        EXPECT_TRUE(fs::exists(path + ".old"));
        saves(Kind::live); // with it in sight, so this is the later one
        EXPECT_FALSE(fs::exists(path + ".old"));
    }
    // A certain later one covers another; the uncertain one stays while there is room.
    put_state({});
    other_build(path, 3, {20, 0, 0});
    other_build(path + ".old", 4, {4, 0, 0});
    change(path + ".old", "INSERT INTO kept VALUES(-1,4)");
    other_build(path + ".old2", 5, {0, 5, 0});
    other_build(path + ".old3", 6, {0, 0, 6});
    saves(Kind::series);
    std::set<int> layouts;
    for (const auto &[layout, turns] : held(state_now()))
        layouts.insert(layout);
    EXPECT_EQ(layouts, (std::set<int>{2, 3, 4, 5})); // the only films stay too
}

// Nor does one that can't be opened keep a save from working; what passes is waited for.
TEST_F(SourceStoreBuilds, AnAsideThatCannotBeOpenedKeepsNoSaveFromWorking)
{
    const io_vfs::Refusing refusing;
    const auto refuse = [&](int error)
    {
        io_vfs::Refusing::on_open = [this, error](const std::string &name)
        { return name.starts_with(path + ".old") ? error : SQLITE_OK; };
    };
    for (const int place : {0, 1, 2}) // nothing; another build's; this one's
        for (const int asides : {1, 3})
            for (const int error : {SQLITE_CANTOPEN, SQLITE_NOMEM, SQLITE_BUSY})
            {
                SCOPED_TRACE(std::to_string(place) + ' ' + std::to_string(asides) + ' ' +
                             std::to_string(error));
                io_vfs::Refusing::on_open = nullptr;
                put_state({});
                for (int at = 1; at <= asides; ++at)
                    other_build(path + kNames[at], 4 + at, {1, 2, 3});
                if (place == 1)
                    other_build(path, 3, {4, 5, 6});
                else if (place == 2)
                    this_build(path, {4, 5, 6});
                const auto before = state_now();
                refuse(error);
                work(
                    [&](Job &job)
                    {
                        const auto store = open(path, Role::writer, job);
                        ASSERT_EQ(store != nullptr, error == SQLITE_CANTOPEN || place == 2);
                        if (store)
                            EXPECT_TRUE(save(*store, job, Kind::live, numbered("new", 5)));
                    });
                if (error != SQLITE_CANTOPEN && place != 2)
                    EXPECT_EQ(state_now(), before);
                for (const auto &[ending, bytes] : before) // each file is there, by some name
                    EXPECT_TRUE(place == 2 ? state_now().contains(ending)
                                           : std::ranges::any_of(state_now(), [&](const auto &now)
                                                                 { return now.second == bytes; }))
                        << ending;
            }
}

// No turn a damaged file may give keeps the next from being one.
TEST_F(SourceStoreBuilds, TheHighestTurnThereIsLeavesRoom)
{
    this_build(path, {4, 5, 6});
    change(path, "UPDATE kept SET turn=9223372036854775807 WHERE list=1");
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            for (int time = 0; time < 3; ++time)
                ASSERT_TRUE(save(*store, job, Kind::live, numbered("new", 5)));
        });
    EXPECT_GT(number(path, "SELECT turn FROM kept WHERE list=0"), 6);
}

// Its own file aside may be the one that can't be read: no new one is made in its place for that.
TEST_F(SourceStoreBuilds, AnOwnFileAsideIsNotForgottenForOneBadRead)
{
    this_build(path + ".old", {1, 2, 3});
    const auto alone = state_now();
    other_build(path, 3, {9, 0, 0});
    const auto beside = state_now();
    for (const auto &state : {alone, beside})
        for (const auto role : {Role::reader, Role::writer})
        {
            put_state(state);
            work(
                [&](Job &job)
                {
                    const io_vfs::Scope io;
                    io_vfs::unreadable = ".old";
                    io_vfs::fail_with = SQLITE_IOERR_NOMEM;
                    EXPECT_EQ(opening(path, role, job), Opened::memory);
                });
            EXPECT_EQ(state_now(), state);
            for (std::uint64_t at = 1; at < 20; ++at)
            {
                put_state(state);
                work(
                    [&](Job &job)
                    {
                        const io_vfs::Scope io;
                        io_vfs::fail_once = true;
                        io_vfs::fail_read_from = at;
                        const auto store = open(path, role, job);
                        if (store && role == Role::writer)
                            (void)save(*store, job, Kind::live, numbered("new", 5));
                    });
                // Nothing was made that hides it.
                work([&](Job &job) { EXPECT_EQ(opening(path, role, job), Opened::ok) << at; });
                const auto turns = held(state_now()).front().second;
                EXPECT_EQ(turns[1], 2) << at;
                EXPECT_EQ(turns[2], 3) << at;
            }
        }
    // A drive that has lost it is told to readers, and keeps no writer from working.
    put_state(beside);
    work(
        [&](Job &job)
        {
            const io_vfs::Scope io;
            io_vfs::unreadable = ".old";
            EXPECT_EQ(opening(path, Role::reader, job), Opened::unreadable);
            const auto store = open(path, Role::writer, job);
            EXPECT_TRUE(store && save(*store, job, Kind::live, numbered("new", 5)));
        });
}

// A damaged file goes to .bad, and one aside takes its place, whatever part of it is damaged.
TEST_F(SourceStoreBuilds, ADamagedFileIsKnownAsOneBesideAnAside)
{
    const auto damage = [&](bool all) // else its last pages, and its turns can be read
    {
        change(path, "UPDATE meta SET value=0 WHERE key='clean'");
        auto bytes = bytes_of(path);
        std::fill(all ? bytes.begin() : bytes.end() - 3 * 8192, bytes.end(), 'z');
        std::ofstream(path, std::ios::binary) << bytes;
    };
    for (const bool all : {true, false})
        for (const bool own : {true, false})
        {
            SCOPED_TRACE(std::string(all ? "all" : "some") + (own ? " own" : " other"));
            put_state({});
            if (own)
                this_build(path + ".old", {1, 2, 3});
            else
                other_build(path + ".old", 3, {1, 2, 3});
            this_build(path, {4, 5, 6}); // each of them later
            damage(all);
            EXPECT_FALSE(SourceStore::has_bad(path));
            work([&](Job &job) { EXPECT_EQ(opening(path, Role::writer, job), Opened::ok); });
            EXPECT_TRUE(SourceStore::has_bad(path));
            // The last whole lists there are.
            const auto now = held(state_now());
            ASSERT_EQ(now.size(), 1u);
            EXPECT_EQ(now[0].second, (Turns{1, 2, 3}));
            EXPECT_EQ(now[0].first, own ? 2 : 3);
            if (!own)
                continue;
            // The writer that found it saves beside those, not into a new file.
            this_build(path + ".old", {1, 2, 3});
            this_build(path, {4, 5, 6});
            damage(all);
            work(
                [&](Job &job)
                {
                    const auto store = open(path, Role::writer, job);
                    ASSERT_TRUE(store && save(*store, job, Kind::live, numbered("new", 5)));
                });
            EXPECT_EQ(held(state_now()).front().second, (Turns{4, 2, 3}));
        }
}

// Its owner is told that another build left a later list.
TEST_F(SourceStoreBuilds, AnOlderOwnListSaysSo)
{
    this_build(path + ".old", {1, 7, 3});
    other_build(path, 3, {4, 6, 0});
    const auto outdated = [&](Role role, Kind kind)
    {
        bool is = false;
        work([&](Job &job) { is = open(path, role, job)->info(job, kind).outdated; });
        return is;
    };
    for (const auto role : {Role::reader, Role::reader, Role::writer})
    {
        EXPECT_TRUE(outdated(role, Kind::live));
        EXPECT_FALSE(outdated(role, Kind::movies));
        EXPECT_FALSE(outdated(role, Kind::series));
    }
    work(
        [&](Job &job)
        {
            const auto store = open(path, Role::writer, job);
            ASSERT_TRUE(save(*store, job, Kind::live, numbered("new", 5)));
            EXPECT_FALSE(store->info(job, Kind::live).outdated);
        });
    EXPECT_FALSE(outdated(Role::reader, Kind::live));
}

// Cut at each step, a removed source's list never comes back once its file is gone.
TEST_F(SourceStoreBuilds, RemoveEndsWithNoListThatComesBack)
{
    this_build(path, {4, 5, 6});
    this_build(path + ".old", {1, 2, 3});
    other_build(path + ".old2", 3, {1, 0, 9});
    for (const char *ending :
         {".bad", ".unreadable", ".unreadable1", ".unreadable9", ".old8", ".old9", ".sort"})
        std::ofstream(path + ending) << "x";
    std::vector<State> states;
    const auto keep = [&] { states.push_back(state_now()); };
    const auto all = state_now();
    work(
        [&](Job &job)
        {
            g_file_step = keep;
            EXPECT_TRUE(SourceStore::remove(path, job));
            g_file_step = nullptr;
        });
    EXPECT_TRUE(state_now().empty());
    // The same with the drive as a power cut would leave it.
    put_state(all);
    work(
        [&](Job &job)
        {
            Unsynced folder(path);
            const auto cut = [&]
            {
                const auto step = std::exchange(g_file_change, nullptr);
                const auto left = folder.after_a_cut();
                states.insert(states.end(), left.begin(), left.end());
                g_file_change = step;
                return left;
            };
            g_file_change = [&](const std::string &from, const std::string &to)
            {
                (void)cut();
                folder.step(from, to);
            };
            g_folder_sync = [&]
            {
                (void)cut();
                folder.sync();
                return 0;
            };
            EXPECT_TRUE(SourceStore::remove(path, job));
            for (const auto &left : cut())
                EXPECT_TRUE(left.empty()) << left.begin()->first;
            g_file_change = nullptr;
            // Not known to be gone for good: that is said.
            put_state(all);
            g_folder_sync = [] { return EIO; };
            EXPECT_FALSE(SourceStore::remove(path, job));
            g_folder_sync = nullptr;
        });
    put_state({});
    unsigned without = 0;
    for (const auto &state : states)
        if (!state.contains(""))
        {
            ++without;
            put_state(state);
            work([&](Job &job) { EXPECT_EQ(opening(path, Role::reader, job), Opened::none); });
            EXPECT_FALSE(fs::exists(path));
        }
    EXPECT_GT(without, 3u);
}

// Only a read that failed says that a part of the drive is bad.
TEST_F(SourceStoreBuilds, AFailedWriteOrLockIsNotUnreadable)
{
    first_list(numbered("film", 60));
    change(path, "UPDATE meta SET value=0 WHERE key='clean'");
    const auto whole = state_now();
    for (const int code : {SQLITE_IOERR_WRITE, SQLITE_IOERR_FSYNC, SQLITE_IOERR_LOCK,
                           SQLITE_IOERR_DELETE, SQLITE_IOERR_READ, SQLITE_IOERR_CORRUPTFS})
    {
        const bool read = code == SQLITE_IOERR_READ || code == SQLITE_IOERR_CORRUPTFS;
        for (std::uint64_t at = 1; at < 12; ++at)
        {
            SCOPED_TRACE(std::to_string(code) + " " + std::to_string(at));
            put_state(whole);
            work(
                [&](Job &job)
                {
                    const io_vfs::Scope io;
                    io_vfs::fail_with = code;
                    io_vfs::fail_read_from = at;
                    EXPECT_EQ(opening(path, Role::writer, job),
                              read ? Opened::unreadable : Opened::failed);
                });
        }
    }
}

// Five bad places, one after the other: the first ones stay taken.
TEST_F(SourceStoreBuilds, BadPartsOfTheDriveStayTaken)
{
    std::vector<ino_t> files;
    const auto number_of = [](const std::string &file)
    {
        struct stat there
        {
        };
        return stat(file.c_str(), &there) == 0 ? there.st_ino : 0;
    };
    work(
        [&](Job &job)
        {
            for (int time = 0; time < 5; ++time)
            {
                this_build(path, {1, 0, 0});
                files.push_back(number_of(path));
                EXPECT_FALSE(SourceStore::set_aside_unreadable(path, job)); // it can be read
                {
                    const io_vfs::Scope io;
                    if (time == 0)
                        io_vfs::fail_read_from = 1; // its first page too
                    else
                        io_vfs::unreadable = fs::path(path).filename().string();
                    ASSERT_TRUE(SourceStore::set_aside_unreadable(path, job));
                }
                EXPECT_TRUE(SourceStore::has_bad(path));
                if (time % 2 == 0) // with a list saved in between, and without
                {
                    const auto store = open(path, Role::writer, job);
                    EXPECT_TRUE(save(*store, job, Kind::live, numbered("live", 5)));
                    EXPECT_TRUE(store->drop_bad());
                    EXPECT_FALSE(SourceStore::has_bad(path)); // that is settled
                }
            }
        });
    ASSERT_EQ(files.size(), 5u);
    EXPECT_EQ(number_of(path + ".unreadable1"), files[0]);
    EXPECT_EQ(number_of(path + ".unreadable2"), files[1]);
    EXPECT_EQ(number_of(path + ".unreadable3"), files[2]);
    EXPECT_EQ(number_of(path + ".unreadable4"), files[4]); // until the next save
    EXPECT_FALSE(fs::exists(path + ".unreadable5"));
}

TEST_F(SourceStoreBuilds, ABatchEndsByItsBytesToo)
{
    const std::string url(100000, 'u'), extra(50000, 'e');
    const std::vector<AltIn> alts(3, AltIn{url, "g"});
    std::vector<std::string> ids;
    for (int at = 0; at < 200; ++at)
        ids.push_back("c" + std::to_string(at));
    std::vector<ChannelIn> in(ids.size());
    for (std::size_t at = 0; at < in.size(); ++at)
    {
        in[at].id = ids[at];
        in[at].name = "Name";
        if (at < 100)
            in[at].alts = alts;
        else
            in[at].extra = extra;
    }
    work(
        [&](Job &job)
        {
            const io_vfs::Scope io;
            const auto store = open(path, Role::writer, job);
            ASSERT_TRUE(save_live(*store, job, in));
            auto scan = store->scan();
            std::vector<std::string> seen;
            for (;;)
            {
                std::vector<ChannelRow> rows;
                io_vfs::counts.read = 0;
                ASSERT_EQ(scan.next(job, &rows), Read::ok);
                // Nor are all rows taken from the drive for it.
                EXPECT_LT(io_vfs::counts.read, SourceStore::ChannelScan::kMostBytes * 5);
                if (rows.empty())
                    break;
                std::size_t bytes = 0;
                for (const auto &row : rows)
                {
                    EXPECT_EQ(row.alts.size(), seen.size() < 100 ? 3u : 0u) << row.id;
                    seen.push_back(row.id);
                    bytes += row.extra.size();
                    for (const auto &alt : row.alts)
                        bytes += alt.url.size();
                }
                EXPECT_LT(bytes, SourceStore::ChannelScan::kMostBytes + 400000);
            }
            EXPECT_EQ(seen, ids);
        });
}

TEST_F(SourceStoreBuilds, ALookupThatFailsGivesNoRows)
{
    const auto rows = numbered("live", 3000);
    first_list(rows, Kind::live);
    std::vector<std::string_view> ids;
    for (const auto &row : rows)
        ids.push_back(row.id);
    unsigned failed = 0;
    for (std::uint64_t at = 1; at < 200; at += 7)
        work(
            [&](Job &job)
            {
                const io_vfs::Scope io;
                const auto reader = open(path, Role::reader, job);
                io_vfs::counts.reads = 0;
                io_vfs::fail_read_from = at;
                const auto found = reader->channels_by_id(job, ids);
                failed += found.state != Read::ok;
                EXPECT_EQ(found.rows.size(), found.state == Read::ok ? ids.size() : 0u);
            });
    EXPECT_GT(failed, 5u);
}

// Nothing is moved or deleted while memory or the drive hides what there is.
TEST_F(SourceStoreList, ALeftoverStaysWhereItIsWhileItCannotBeRead)
{
    const auto rows = numbered("film", 30);
    const auto old = path + ".old";
    foreign(rows);
    const auto theirs = bytes_of(path);
    fs::remove(path);
    first_list(rows);
    const auto ours = bytes_of(path);
    for (const int code : {SQLITE_IOERR_READ, SQLITE_IOERR_NOMEM})
        for (const auto role : {Role::reader, Role::writer})
        {
            bool failed = true;
            for (std::uint64_t at = 1; failed; ++at)
            {
                SCOPED_TRACE(std::to_string(code) + " " + std::to_string(static_cast<int>(role)) +
                             " " + std::to_string(at));
                fs::remove(old + "2");
                std::ofstream(path, std::ios::binary) << theirs;
                std::ofstream(old, std::ios::binary) << ours;
                work(
                    [&](Job &job)
                    {
                        {
                            const io_vfs::Scope io;
                            io_vfs::fail_with = code;
                            io_vfs::fail_read_from = at;
                            (void)opening(path, role, job);
                            failed = io_vfs::counts.reads >= at;
                        }
                        EXPECT_FALSE(fs::exists(path + ".bad"));
                        EXPECT_TRUE(bytes_of(path) == ours || bytes_of(old) == ours);
                        EXPECT_EQ(opening(path, role, job), Opened::ok);
                    });
                EXPECT_TRUE(bytes_of(path) == ours);
                if (HasFailure())
                    return;
            }
        }
}

TEST_F(SourceStoreList, AnUnreadableFileIsSetAsideOnlyWhenAsked)
{
    const auto rows = numbered("film", 300);
    first_list(rows);
    change(path, "UPDATE meta SET value=0 WHERE key='clean'"); // so that it is checked
    const auto bytes = bytes_of(path);
    work(
        [&](Job &job)
        {
            EXPECT_FALSE(SourceStore::has_bad(path));
            for (int i = 0; i < 3; ++i) // however often
            {
                const io_vfs::Scope io;
                io_vfs::fail_read_from = 12;
                EXPECT_EQ(opening(path, Role::writer, job), Opened::unreadable);
                EXPECT_EQ(opening(path, Role::reader, job), Opened::unreadable);
            }
            EXPECT_TRUE(bytes_of(path) == bytes);
            EXPECT_EQ(files().size(), 1u);
            {
                const auto store = open(path, Role::writer, job);
                ASSERT_TRUE(store); // the drive was fine again
                EXPECT_FALSE(SourceStore::set_aside_unreadable(path, job)); // it is in use
            }
            const auto whole = bytes_of(path);
            const auto reader = open(path, Role::reader, job);
            EXPECT_EQ(reader->titles(job, {}).state, Read::ok);
            {
                const io_vfs::Scope io;
                io_vfs::fail_read_from = 12;
                ASSERT_TRUE(SourceStore::set_aside_unreadable(path, job));
            }
            EXPECT_EQ(reader->titles(job, {}).state, Read::none);
            EXPECT_TRUE(bytes_of(path + ".unreadable") == whole);
            EXPECT_TRUE(SourceStore::has_bad(path));
            EXPECT_FALSE(SourceStore::set_aside_unreadable(path, job)); // nothing there
            const auto store = open(path, Role::writer, job);
            ASSERT_TRUE(store && save(*store, job, Kind::movies, rows));
            std::ofstream(path + ".bad") << "damaged";
            EXPECT_FALSE(open(path, Role::reader, job)->drop_bad());
            EXPECT_TRUE(store->drop_bad());
            EXPECT_FALSE(fs::exists(path + ".bad"));
            EXPECT_TRUE(bytes_of(path + ".unreadable1") ==
                        whole); // it keeps its place on the drive
        });
    EXPECT_EQ(films(path), sorted_ids(rows));
    work(
        [&](Job &job)
        {
            std::ofstream(path + ".old") << "x";
            EXPECT_TRUE(SourceStore::remove(path, job));
        });
    EXPECT_TRUE(files().empty());
}

// The one page quick_check names without saying why: the drive, or memory.
TEST_F(SourceStoreList, APageTheCheckCannotGetIsReadAgain)
{
    const std::string plot(50000, 'p');
    first_list(numbered("film", 30));
    work(
        [&](Job &job)
        {
            const Details details{"x", plot, "", "", "", true};
            ASSERT_TRUE(open(path, Role::writer, job)->save_details(job, {&details, 1}));
        });
    change(path, "UPDATE meta SET value=0 WHERE key='clean'");
    std::set<Opened> met;
    for (const int code : {SQLITE_IOERR_READ, SQLITE_IOERR_NOMEM})
        for (std::uint64_t at = 1; at < 40; ++at)
            work(
                [&](Job &job)
                {
                    const auto copy = crash_copy();
                    const io_vfs::Scope io;
                    io_vfs::fail_with = code;
                    io_vfs::fail_read_from = at;
                    const auto result = opening(copy, Role::writer, job);
                    if (io_vfs::counts.reads < at || result == Opened::ok) // checked before
                        return;
                    met.insert(result);
                    EXPECT_EQ(result,
                              code == SQLITE_IOERR_NOMEM ? Opened::memory : Opened::unreadable)
                        << at << " " << code;
                    EXPECT_FALSE(fs::exists(copy + ".bad"));
                });
    EXPECT_EQ(met.size(), 2u);
}
} // namespace
