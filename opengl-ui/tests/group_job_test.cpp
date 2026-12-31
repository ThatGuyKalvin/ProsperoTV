// ProsperoTV - The group job: versions across sources, a cluster at a time, and the groups file.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
// Every title here is invented.
#include "host_platform.hpp"
#include "tv/group_job.hpp"
#include "tv/group_store.hpp"
#include "tv/source_store.hpp"
#include <sqlite3.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
using namespace ptv::store;
using ptv::GroupOutcome;
using ptv::GroupReport;
using ptv::GroupStore;
using ptv::SourceStore;
using ptv::jobs::JobClass;
namespace fs = std::filesystem;

bool poll_until(const std::function<bool()> &done,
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
    explicit Job(JobClass job_class = JobClass::flush) : ptv::jobs::Job(job_class)
    {
    }
    void run() override
    {
    }
};
// On a thread of its own, as every use of the stores must be.
void work(const std::function<void(Job &)> &body, JobClass job_class = JobClass::flush)
{
    std::thread(
        [&]
        {
            Job job(job_class);
            body(job);
        })
        .join();
}
struct Beside
{
    std::thread thread;
    std::atomic<bool> done{false};
    Beside(std::function<void(Job &)> body, JobClass job_class = JobClass::flush)
        : thread(
              [this, body = std::move(body), job_class]
              {
                  Job job(job_class);
                  body(job);
                  done = true;
              })
    {
    }
    ~Beside()
    {
        thread.join();
    }
};

struct Film
{
    std::string id, name;
    std::int64_t tmdb = 0;
    int year = 0;
};
std::uint64_t fp_of(int source)
{
    return 0x1000u + static_cast<std::uint64_t>(source);
}
std::string skey(int source, Kind kind, const std::string &id)
{
    char prefix[48];
    std::snprintf(prefix, sizeof(prefix), "vod:%016llx:%d:",
                  static_cast<unsigned long long>(fp_of(source)), static_cast<int>(kind));
    return prefix + id;
}
Film film(int source, const std::string &id, const std::string &name, std::int64_t tmdb = 0,
          int year = 0, Kind kind = Kind::movies)
{
    return {skey(source, kind, id), name, tmdb, year};
}

bool save(SourceStore &store, Job &job, Kind kind, const std::vector<Film> &films)
{
    std::vector<TitleIn> in;
    in.reserve(films.size());
    for (const auto &film : films)
    {
        auto &to = in.emplace_back();
        to.id = film.id;
        to.name = film.name;
        if (film.tmdb > 0)
            to.tmdb = film.tmdb;
        to.year = film.year;
    }
    const auto writer = store.write(kind, 1000, job);
    if (!writer || !writer->stage(std::span<const TitleIn>(in)))
        return false;
    for (;;)
        if (const auto step = writer->order_chunk(); step != SourceStore::Writer::Step::more)
            return step == SourceStore::Writer::Step::done && writer->flip();
}

struct Row
{
    std::string grp, head;
    bool operator==(const Row &) const = default;
};
using Groups = std::map<std::string, Row>; // skey -> its group's key and head

class GroupJobTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        host::reset();
        char pattern[] = "/tmp/prosperotv-group-job-XXXXXX";
        dir = mkdtemp(pattern);
        groups_path = dir + "/prosperotv-groups.sqlite3";
    }
    void TearDown() override
    {
        host::reset();
        fs::remove_all(dir);
    }
    std::string path(int source) const
    {
        return dir + "/source-" + std::to_string(source) + ".lists.sqlite3";
    }
    void fill(int source, const std::vector<Film> &movies, const std::vector<Film> &series = {})
    {
        work(
            [&](Job &job)
            {
                const auto store = SourceStore::open(path(source), fp_of(source), Role::writer, job);
                ASSERT_TRUE(store);
                ASSERT_TRUE(save(*store, job, Kind::movies, movies));
                ASSERT_TRUE(save(*store, job, Kind::series, series));
                store->prune(job);
            });
    }
    // Readers of these sources, in this order, opened on a thread of their own.
    std::vector<std::unique_ptr<SourceStore>> readers(const std::vector<int> &order)
    {
        std::vector<std::unique_ptr<SourceStore>> stores;
        work(
            [&](Job &job)
            {
                for (const int source : order)
                {
                    stores.push_back(
                        SourceStore::open(path(source), fp_of(source), Role::reader, job));
                    EXPECT_TRUE(stores.back()) << source;
                }
            });
        return stores;
    }
    GroupReport build(const std::vector<std::unique_ptr<SourceStore>> &stores,
                      const std::string &file)
    {
        GroupReport report;
        work(
            [&](Job &job)
            {
                const auto groups = GroupStore::open(file, GroupStore::Role::writer, job);
                ASSERT_TRUE(groups);
                std::vector<const SourceStore *> views;
                for (const auto &store : stores)
                    views.push_back(store.get());
                report = ptv::build_groups(job, *groups, views, "set");
            },
            JobClass::group);
        return report;
    }
    GroupReport build(const std::vector<int> &order)
    {
        return build(readers(order), groups_path);
    }
    // The current generation, read straight from the file.
    static Groups dump(const std::string &file, std::int64_t *rows = nullptr)
    {
        Groups out;
        sqlite3 *db = nullptr;
        sqlite3_stmt *statement = nullptr;
        EXPECT_EQ(sqlite3_open_v2(file.c_str(), &db, SQLITE_OPEN_READONLY, nullptr), SQLITE_OK);
        EXPECT_EQ(sqlite3_prepare_v2(db,
                                     "SELECT skey, grp, head FROM member WHERE gen="
                                     "(SELECT value FROM meta WHERE key='gen')",
                                     -1, &statement, nullptr),
                  SQLITE_OK);
        while (sqlite3_step(statement) == SQLITE_ROW)
            out[reinterpret_cast<const char *>(sqlite3_column_text(statement, 0))] = {
                reinterpret_cast<const char *>(sqlite3_column_text(statement, 1)),
                reinterpret_cast<const char *>(sqlite3_column_text(statement, 2))};
        sqlite3_finalize(std::exchange(statement, nullptr));
        if (rows && sqlite3_prepare_v2(db, "SELECT count(*) FROM member", -1, &statement,
                                       nullptr) == SQLITE_OK &&
            sqlite3_step(statement) == SQLITE_ROW)
            *rows = sqlite3_column_int64(statement, 0);
        sqlite3_finalize(statement);
        sqlite3_close(db);
        return out;
    }
    static void change(const std::string &file, const char *sql)
    {
        sqlite3 *db = nullptr;
        ASSERT_EQ(sqlite3_open_v2(file.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr), SQLITE_OK);
        EXPECT_EQ(sqlite3_exec(db, sql, nullptr, nullptr, nullptr), SQLITE_OK);
        sqlite3_close(db);
    }
    std::int64_t current_gen()
    {
        std::int64_t gen = -1;
        work(
            [&](Job &job)
            {
                const auto groups = GroupStore::open(groups_path, GroupStore::Role::reader, job);
                ASSERT_TRUE(groups);
                gen = groups->info().gen;
            });
        return gen;
    }
    std::string dir, groups_path;
};

// A small catalog over three sources with every rule in it.
void small_catalog(std::vector<Film> (&movies)[3], std::vector<Film> (&series)[3])
{
    movies[0] = {film(0, "1", "Lantern Bay", 101, 2001), film(0, "2", "Quiet Harbour"),
                 film(0, "3", "Red Kettle", 5), film(0, "4", "Lonely Moor", 9),
                 film(0, "5", "Amber Field", 77), film(0, "6", "Zephyr Line", 300, 1990),
                 film(0, "7", "Night Owl", 400, 2010)};
    movies[1] = {film(1, "1", "LANTERN BAY 4K", 101, 2001), film(1, "2", "Quiet Harbour"),
                 film(1, "3", "Red Kettle", 6), film(1, "5", "Amber Field"),
                 film(1, "6", "Zephyr Line", 300, 1990), film(1, "7", "The Night Owl", 400, 2010)};
    movies[2] = {film(2, "1", "Lantern Bay"), film(2, "3", "Red Kettle"),
                 film(2, "6", "Zephyr  Line"), film(2, "7", "The  Night Owl")};
    series[0] = {film(0, "s1", "Copper Coast", 900, 0, Kind::series)};
    series[1] = {film(1, "s1", "Copper Coast", 900, 0, Kind::series)};
    series[2] = {film(2, "s1", "Copper  Coast", 0, 0, Kind::series)};
}

TEST_F(GroupJobTest, GroupsByTmdbThenByTitle)
{
    std::vector<Film> movies[3], series[3];
    small_catalog(movies, series);
    for (int source = 0; source < 3; ++source)
        fill(source, movies[source], series[source]);
    const auto report = build({0, 1, 2});
    ASSERT_EQ(report.outcome, GroupOutcome::done);
    EXPECT_EQ(report.gen, 1);
    const auto m = [](int source, const char *id) { return skey(source, Kind::movies, id); };
    const auto s = [](int source, const char *id) { return skey(source, Kind::series, id); };
    const Groups expected = {
        // Pass 1 by id, then the untitled copy by its title; "lantern bay" is the first fold.
        {m(0, "1"), {m(0, "1"), m(0, "1")}},
        {m(1, "1"), {m(0, "1"), m(0, "1")}},
        {m(2, "1"), {m(0, "1"), m(0, "1")}},
        // No id anywhere: by title alone.
        {m(0, "2"), {m(0, "2"), m(0, "2")}},
        {m(1, "2"), {m(0, "2"), m(0, "2")}},
        // A titled one alone and an untitled copy.
        {m(0, "5"), {m(0, "5"), m(0, "5")}},
        {m(1, "5"), {m(0, "5"), m(0, "5")}},
        // The untitled copy's fold comes first: the head moves to it.
        {m(0, "6"), {m(0, "6"), m(2, "6")}},
        {m(1, "6"), {m(0, "6"), m(2, "6")}},
        {m(2, "6"), {m(0, "6"), m(2, "6")}},
        // Joined through "the night owl"; the head stays "night owl", outside that bucket.
        {m(0, "7"), {m(0, "7"), m(0, "7")}},
        {m(1, "7"), {m(0, "7"), m(0, "7")}},
        {m(2, "7"), {m(0, "7"), m(0, "7")}},
        {s(0, "s1"), {s(0, "s1"), s(2, "s1")}},
        {s(1, "s1"), {s(0, "s1"), s(2, "s1")}},
        {s(2, "s1"), {s(0, "s1"), s(2, "s1")}},
    };
    std::int64_t rows = 0;
    EXPECT_EQ(dump(groups_path, &rows), expected);
    EXPECT_EQ(rows, static_cast<std::int64_t>(expected.size()));
    EXPECT_EQ(report.rows, static_cast<std::int64_t>(expected.size()));

    work(
        [&](Job &job)
        {
            const auto groups = GroupStore::open(groups_path, GroupStore::Role::reader, job);
            ASSERT_TRUE(groups);
            const auto info = groups->info();
            EXPECT_EQ(info.state, ptv::groups::Read::ok);
            EXPECT_EQ(info.sources, "set");
            const std::string a = m(1, "6"), b = m(0, "3"), c = m(2, "7");
            const std::vector<std::string_view> keys = {a, b, c};
            const auto found = groups->members(info.gen, keys);
            ASSERT_EQ(found.rows.size(), 2u); // red kettle has none
            EXPECT_EQ(found.rows[0].skey, a);
            EXPECT_EQ(found.rows[0].head, m(2, "6"));
            EXPECT_EQ(found.rows[1].skey, c);
            const auto group = groups->group(info.gen, m(0, "1"));
            ASSERT_EQ(group.rows.size(), 3u);
            EXPECT_EQ(group.rows[2].skey, m(2, "1"));
            EXPECT_EQ(group.rows[2].kind, static_cast<int>(Kind::movies));
        });

    // Again: the next generation, and the old one pruned.
    const auto again = build({2, 0, 1});
    ASSERT_EQ(again.outcome, GroupOutcome::done);
    EXPECT_EQ(again.gen, 2);
    EXPECT_EQ(dump(groups_path, &rows), expected);
    EXPECT_EQ(rows, static_cast<std::int64_t>(expected.size()));
}

// Invented catalogs where every source holds most titles, some without an id, some renamed.
std::vector<Film> generated(int source, unsigned count, unsigned big = 0)
{
    static const char *const kWords[] = {"Amber", "Bay",   "Copper", "Dune",  "Ember", "Fern",
                                         "Glade", "Harbor", "Isle",  "Juniper", "Kestrel",
                                         "Lumen", "Moor",  "North", "Orchid", "Pine"};
    std::vector<Film> films;
    for (unsigned n = 0; n < count; ++n)
    {
        const unsigned mix = (n * 2654435761u) ^ static_cast<unsigned>(source * 40503);
        if (mix % 11 == static_cast<unsigned>(source)) // missing from this source
            continue;
        std::string name = std::string(kWords[n % 16]) + " " + kWords[(n / 16) % 16] + " " +
                           std::to_string(n / 256);
        if (mix % 7 == 0)
            name += " (4K)";
        if (mix % 13 == 1)
            name = "EN - " + name;
        const std::int64_t tmdb = mix % 5 == 0 ? 0 : 10000 + n;
        films.push_back(film(source, std::to_string(n), name, tmdb, 1950 + static_cast<int>(n % 70)));
    }
    // One id shared by `big` different titles in each source.
    for (unsigned n = 0; n < big; ++n)
        films.push_back(film(source, "big" + std::to_string(n),
                             "Saga Part " + std::to_string(n), 999999, 2000));
    return films;
}

TEST_F(GroupJobTest, SameResultForAnySourceOrder)
{
    for (int source = 0; source < 4; ++source)
        fill(source, generated(source, 600, 5), generated(source, 50));
    std::vector<int> order = {0, 1, 2, 3};
    std::optional<Groups> first;
    int runs = 0;
    do
    {
        const auto file = dir + "/groups-" + std::to_string(runs++) + ".sqlite3";
        const auto report = build(readers(order), file);
        ASSERT_EQ(report.outcome, GroupOutcome::done);
        const auto groups = dump(file);
        if (!first)
        {
            first = groups;
            EXPECT_GT(groups.size(), 1000u);
        }
        else
            EXPECT_EQ(groups, *first) << "order " << order[0] << order[1] << order[2] << order[3];
    } while (std::next_permutation(order.begin(), order.end()));
    EXPECT_EQ(runs, 24);
}

// 4 x 203k is the plan's size; at -O1 under the sanitizers that takes minutes to save, so this
// is 4 x 20k. What is held does not depend on the catalog's size, only on the largest cluster.
TEST_F(GroupJobTest, MemoryIsBoundedByTheLargestCluster)
{
    constexpr unsigned kTitles = 20000, kBig = 60;
    for (int source = 0; source < 4; ++source)
        fill(source, generated(source, kTitles, kBig));
    const auto report = build({0, 1, 2, 3});
    ASSERT_EQ(report.outcome, GroupOutcome::done);
    EXPECT_GT(report.rows, 50000);
    EXPECT_EQ(report.largest, 4u * kBig);
    // Each cursor's batch, a lookup's worth of clusters, and the largest one.
    EXPECT_LE(report.held_most, 4u * ptv::group_job::kBatch + ptv::group_job::kBatch +
                                    report.largest);
    EXPECT_GE(report.held_most, report.largest);
    EXPECT_LT(report.held_most * 20, 4u * kTitles);
}

TEST_F(GroupJobTest, InterruptedKeepsTheOldGroups)
{
    std::vector<Film> movies[3], series[3];
    small_catalog(movies, series);
    for (int source = 0; source < 3; ++source)
        fill(source, movies[source], series[source]);
    std::vector<ptv::GroupSource> sources;
    for (int source = 0; source < 3; ++source)
        sources.push_back({path(source), fp_of(source)});
    // A source with no file yet has no lists.
    sources.push_back({dir + "/source-9.lists.sqlite3", fp_of(9)});
    ptv::jobs::Scheduler jobs(nullptr);
    const auto run = [&](unsigned skip, bool interrupt)
    {
        const auto job = std::make_shared<ptv::GroupJob>(groups_path, sources, "set");
        const auto hold = interrupt ? host::hold({"ptv-group", "batch", 0, skip}) : 0u;
        jobs.run_now(job);
        if (interrupt)
        {
            EXPECT_TRUE(poll_until([&] { return host::held(hold); }));
            jobs.interrupt_one(job);
            host::release(hold);
        }
        EXPECT_TRUE(poll_until([&] { return job->ended(); }));
        return job->report();
    };
    const auto first = run(0, false);
    ASSERT_EQ(first.outcome, GroupOutcome::done);
    const auto before = dump(groups_path);
    ASSERT_FALSE(before.empty());

    // Amber Field goes from the second source: its group goes with it, once rebuilt.
    movies[1].erase(movies[1].begin() + 3);
    fill(1, movies[1], series[1]);
    for (const unsigned skip : {2u, 5u, 9u})
    {
        const auto cut = run(skip, true);
        EXPECT_EQ(cut.outcome, GroupOutcome::interrupted) << skip;
        EXPECT_EQ(cut.gen, 1) << skip;
        EXPECT_EQ(current_gen(), 1);
        EXPECT_EQ(dump(groups_path), before) << skip;
    }
    const auto again = run(0, false);
    ASSERT_EQ(again.outcome, GroupOutcome::done);
    EXPECT_EQ(again.gen, 2);
    std::int64_t rows = 0;
    const auto after = dump(groups_path, &rows);
    EXPECT_EQ(after.size(), before.size() - 2);
    EXPECT_EQ(after.count(skey(0, Kind::movies, "5")), 0u);
    EXPECT_EQ(rows, static_cast<std::int64_t>(after.size())); // cut generations pruned
    const ptv::jobs::AllowBlocking end("test");
    jobs.shutdown();
}

// A save going on in a source: the read is asked again at once and goes through between two of
// its transactions.
TEST_F(GroupJobTest, ABusySourceIsAskedAgainAtOnce)
{
    const auto films = generated(0, 3000);
    fill(0, films);
    fill(1, generated(1, 3000));
    const auto stores = readers({0, 1});
    const auto hold = host::hold({"ptv-vod", "store/commit"});
    Beside writer(
        [&](Job &job)
        {
            const auto store = SourceStore::open(path(0), fp_of(0), Role::writer, job);
            EXPECT_TRUE(store && save(*store, job, Kind::movies, films));
        });
    ASSERT_TRUE(poll_until([&] { return host::held(hold); }));
    std::atomic<bool> built{false};
    GroupReport report;
    Beside group([&](Job &) { report = build(stores, groups_path); built = true; });
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    EXPECT_FALSE(built.load()); // still asking
    host::release(hold);
    ASSERT_TRUE(poll_until([&] { return built.load() && writer.done.load(); }));
    EXPECT_EQ(report.outcome, GroupOutcome::done);
    EXPECT_GT(report.rows, 1000);
}

TEST_F(GroupJobTest, ASourceBusyTooLongIsReportedAndTheOldGroupsStay)
{
    fill(0, generated(0, 400));
    fill(1, generated(1, 400));
    ASSERT_EQ(build({0, 1}).outcome, GroupOutcome::done);
    const auto before = dump(groups_path);
    const auto stores = readers({1, 0});
    const auto hold = host::hold({"ptv-vod", "store/commit"});
    Beside writer(
        [&](Job &job)
        {
            const auto store = SourceStore::open(path(0), fp_of(0), Role::writer, job);
            EXPECT_TRUE(store && save(*store, job, Kind::movies, generated(0, 400)));
        });
    ASSERT_TRUE(poll_until([&] { return host::held(hold); }));
    const auto started = std::chrono::steady_clock::now();
    const auto report = build(stores, groups_path);
    EXPECT_GE(std::chrono::steady_clock::now() - started,
              std::chrono::milliseconds(ptv::group_job::kBusyMs));
    host::release(hold);
    EXPECT_EQ(report.outcome, GroupOutcome::busy);
    EXPECT_EQ(report.source, 1u); // the second store given
    EXPECT_EQ(report.gen, 1);
    EXPECT_EQ(dump(groups_path), before);
}

TEST_F(GroupJobTest, AStaleListIsReportedAndTheOldGroupsStay)
{
    for (int source = 0; source < 3; ++source)
        fill(source, generated(source, 300));
    ASSERT_EQ(build({0, 1, 2}).outcome, GroupOutcome::done);
    const auto before = dump(groups_path);
    change(path(2), "UPDATE list SET keys=keys+1 WHERE name='movies'");
    const auto report = build({0, 1, 2});
    EXPECT_EQ(report.outcome, GroupOutcome::stale);
    EXPECT_EQ(report.source, 2u);
    EXPECT_EQ(report.gen, 1);
    EXPECT_EQ(dump(groups_path), before);
}

// A list saved again while the job reads it: the job starts over and groups the new one.
TEST_F(GroupJobTest, ASaveMeanwhileStartsTheBuildAgain)
{
    std::vector<Film> movies[3], series[3];
    small_catalog(movies, series);
    for (int source = 0; source < 3; ++source)
        fill(source, movies[source], series[source]);
    const auto stores = readers({0, 1, 2});
    const auto hold = host::hold({"ptv-group", "batch", 0, 1}); // the first source has read
    std::atomic<bool> built{false};
    GroupReport report;
    Beside group([&](Job &) { report = build(stores, groups_path); built = true; });
    ASSERT_TRUE(poll_until([&] { return host::held(hold); }));
    work(
        [&](Job &job)
        {
            const auto store = SourceStore::open(path(0), fp_of(0), Role::writer, job);
            ASSERT_TRUE(store);
            movies[0].push_back(film(0, "8", "Quiet Harbour"));
            ASSERT_TRUE(save(*store, job, Kind::movies, movies[0]));
        });
    host::release(hold);
    ASSERT_TRUE(poll_until([&] { return built.load(); }));
    EXPECT_EQ(report.outcome, GroupOutcome::done);
    EXPECT_EQ(report.restarts, 1u);
    const auto groups = dump(groups_path);
    EXPECT_EQ(groups.at(skey(0, Kind::movies, "8")).grp, skey(0, Kind::movies, "2"));
}

TEST_F(GroupJobTest, AnUnreadableGroupsFileIsMadeAgain)
{
    {
        FILE *file = std::fopen(groups_path.c_str(), "wb");
        ASSERT_TRUE(file);
        std::fputs("not a database, and long enough to look like one's header....", file);
        std::fclose(file);
    }
    fill(0, generated(0, 100));
    fill(1, generated(1, 100));
    const auto report = build({0, 1});
    EXPECT_EQ(report.outcome, GroupOutcome::done);
    EXPECT_EQ(report.gen, 1);
    EXPECT_FALSE(dump(groups_path).empty());
}

TEST_F(GroupJobTest, TransactionsHoldAtMostAChunk)
{
    work(
        [&](Job &job)
        {
            const auto groups = GroupStore::open(groups_path, GroupStore::Role::writer, job);
            ASSERT_TRUE(groups);
            {
                const auto build = groups->build();
                ASSERT_TRUE(build);
                for (int n = 0; n < 4500; ++n)
                {
                    const auto key = "k" + std::to_string(n);
                    ASSERT_TRUE(build->put({key, 1, "g" + std::to_string(n / 2), key}));
                }
                std::optional<ptv::groups::Member> found;
                ASSERT_TRUE(build->find("k4499", &found)); // not committed yet, still seen
                ASSERT_TRUE(found);
                EXPECT_EQ(found->grp, "g2249");
                ASSERT_TRUE(build->flip("a"));
            }
            {
                // Left before its flip: the old generation stays, and the next build clears it.
                const auto build = groups->build();
                ASSERT_TRUE(build);
                EXPECT_EQ(build->gen(), 2);
                for (int n = 0; n < 2500; ++n)
                    ASSERT_TRUE(build->put({"k" + std::to_string(n), 1, "x", "x"}));
            }
            EXPECT_EQ(groups->info().gen, 1);
            EXPECT_EQ(groups->info().sources, "a");
            EXPECT_EQ(groups->rows(), 4500 + 2000); // the last chunk was rolled back
            ASSERT_TRUE(groups->prune());
            EXPECT_EQ(groups->rows(), 4500);
            const auto group = groups->group(1, "g7");
            ASSERT_EQ(group.rows.size(), 2u);
            EXPECT_EQ(group.rows[0].skey, "k14");
        });
}
} // namespace
