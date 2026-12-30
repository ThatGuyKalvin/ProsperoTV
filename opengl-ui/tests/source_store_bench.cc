// ProsperoTV - Opt-in benchmark: saving, paging and searching a full-size source store.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
//
// usage: tools/bench-source-store.sh [folder]
#include "io_vfs.hpp"
#include "tv/source_store.hpp"
#include <sqlite3.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <malloc.h>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

// What tv/workers.cpp asks of the machine, for this thread alone.
namespace ptv::platform
{
std::uintptr_t current_thread()
{
    return static_cast<std::uintptr_t>(pthread_self());
}
bool same_thread(std::uintptr_t first, std::uintptr_t second)
{
    return first == second;
}
void sleep_ms(unsigned milliseconds)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
}
std::uint64_t unix_time()
{
    return static_cast<std::uint64_t>(std::time(nullptr));
}
} // namespace ptv::platform

void count_heap(void *block, bool taken);
void *operator new(std::size_t size)
{
    void *block = std::malloc(size ? size : 1);
    if (block == nullptr)
        std::abort();
    count_heap(block, true);
    return block;
}
void operator delete(void *block) noexcept
{
    count_heap(block, false);
    std::free(block);
}
void operator delete(void *block, std::size_t) noexcept
{
    operator delete(block);
}

namespace
{
using namespace ptv::store;
using ptv::SourceStore;
using Clock = std::chrono::steady_clock;

struct Job : ptv::jobs::Job
{
    Job() : ptv::jobs::Job(ptv::jobs::JobClass::flush)
    {
    }
    void run() override
    {
    }
};
double ms_since(Clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}
// This thread's own time: other work on the machine does not count.
double cpu_ms()
{
    timespec now{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
    return static_cast<double>(now.tv_sec) * 1e3 + static_cast<double>(now.tv_nsec) / 1e6;
}
[[noreturn]] void fail(const char *what)
{
    std::fprintf(stderr, "failed: %s\n", what);
    std::exit(1);
}

// ---- what the store takes from the heap beside SQLite's own ----
std::size_t g_heap = 0, g_heap_peak = 0;
thread_local bool g_counting = false;

// ---- the process's peak memory ----
double status_mb(const char *field)
{
    std::ifstream file("/proc/self/status");
    std::string line;
    while (std::getline(file, line))
        if (line.starts_with(field))
            return std::atof(line.c_str() + std::strlen(field) + 1) / 1024.0;
    return 0;
}
void reset_peak()
{
    std::ofstream("/proc/self/clear_refs") << "5";
}

double file_mb(const std::string &path)
{
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    return error ? 0 : static_cast<double>(size) / 1e6;
}
std::string store_path; // to print its size within a save

// ---- synthetic names: made-up words, some far more common than others ----
struct Names
{
    std::vector<std::string> words;
    std::mt19937_64 random{20261230};
    Names()
    {
        const char *starts[] = {"b", "br", "c", "d", "dr", "f", "g",  "k", "l", "m",
                                "n", "p",  "r", "s", "st", "t", "tr", "v", "w", "z"};
        const char *middles[] = {"a", "e", "i", "o", "u", "ai", "ou"};
        const char *ends[] = {"", "l", "n", "r", "s", "t", "m", "nd"};
        while (words.size() < 60000)
        {
            std::string word;
            for (unsigned part = 0, parts = 1 + random() % 3; part < parts; ++part)
                word.append(starts[random() % 20])
                    .append(middles[random() % 7])
                    .append(ends[random() % 8]);
            if (word.size() >= 3)
                words.push_back(std::move(word));
        }
    }
    const std::string &word()
    {
        // Cubed: the first words come up again and again.
        const double at = std::uniform_real_distribution<>(0, 1)(random);
        return words[static_cast<std::size_t>(at * at * at * 59999.0)];
    }
};

struct Made // one row's texts
{
    std::string id, name, logo, url;
    std::vector<std::string> words;
};
struct Size
{
    unsigned channels, films, series;
};

class Source
{
  public:
    explicit Source(Names &names) : names_(names)
    {
    }
    Made make(Kind kind, unsigned at)
    {
        Made row;
        const auto number = std::to_string(100000 + at);
        row.id = "xtream-1311768467294899695-" +
                 std::string(kind == Kind::live     ? "live-"
                             : kind == Kind::movies ? "movie-"
                                                    : "series-") +
                 number;
        const unsigned words = 1 + static_cast<unsigned>(names_.random() % 5);
        for (unsigned i = 0; i < words; ++i)
            row.words.push_back(names_.word());
        for (const auto &word : row.words)
            row.name += (row.name.empty() ? "" : " ") + word;
        if (kind == Kind::live)
        {
            row.name = "UK: " + row.name + (at % 3 ? " HD" : " FHD");
            row.url = "http://provider.invalid:8080/live/user1234/pass5678/" + number + ".ts";
        }
        else
        {
            row.name = row.name + " (" + std::to_string(1960 + at % 66) + ")";
        }
        row.logo = "https://image.invalid/t/p/w600_and_h900/poster" + number + ".jpg";
        return row;
    }
    // Made and staged 2,000 at a time, as a download would be; returns the milliseconds.
    double save(SourceStore &store, Kind kind, unsigned rows, Job &job,
                std::map<std::string, unsigned> *prefixes = nullptr, bool prune = true)
    {
        double spent = 0;
        g_heap = std::size_t{1} << 30; // room for blocks from before
        g_heap_peak = g_heap;
        g_counting = true;
        auto writer = store.write(kind, 1800000000, job);
        g_counting = false;
        if (!writer)
            fail("write");
        std::vector<CategoryRow> cats;
        for (unsigned cat = 0; cat <= rows / 500; ++cat)
            cats.push_back({cat, "Group " + std::to_string(cat), 500, 0, cat});
        if (!writer->categories(cats))
            fail("categories");
        double staged = 0, slowest = 0, pruned = 0;
        for (unsigned at = 0; at < rows; at += 2000)
        {
            const unsigned count = std::min(2000u, rows - at);
            std::vector<Made> made;
            for (unsigned i = 0; i < count; ++i)
                made.push_back(make(kind, at + i));
            if (prefixes)
                for (const auto &row : made)
                    for (const auto &word : row.words)
                        ++(*prefixes)[word.substr(0, 3)];
            const auto started = Clock::now();
            bool ok = false;
            if (kind == Kind::live)
            {
                std::vector<ChannelIn> in(count);
                for (unsigned i = 0; i < count; ++i)
                {
                    in[i].id = made[i].id;
                    in[i].name = made[i].name;
                    in[i].cat = (at + i) / 500;
                    in[i].number = at + i;
                    in[i].logo = made[i].logo;
                    in[i].url = made[i].url;
                }
                g_counting = true;
                ok = writer->stage(std::span<const ChannelIn>(in));
                g_counting = false;
            }
            else
            {
                std::vector<TitleIn> in(count);
                for (unsigned i = 0; i < count; ++i)
                {
                    in[i].id = made[i].id;
                    in[i].name = made[i].name;
                    if (i % 10 < 7)
                        in[i].tmdb = static_cast<std::int64_t>((at + i) * 7919ull % 1000003);
                    in[i].year = 1960 + static_cast<int>((at + i) % 66);
                    in[i].cat = (at + i) / 500;
                    in[i].added = 1700000000 - at - i;
                    in[i].logo = made[i].logo;
                    in[i].rating = static_cast<int>(i % 100);
                    in[i].ext = "mkv";
                }
                g_counting = true;
                ok = writer->stage(std::span<const TitleIn>(in));
                g_counting = false;
            }
            if (!ok)
                fail("stage");
            staged += ms_since(started);
        }
        const double cpu = cpu_ms();
        const auto ordering = Clock::now();
        g_counting = true;
        for (;;)
        {
            const auto chunk = Clock::now();
            const auto step = writer->order_chunk();
            slowest = std::max(slowest, ms_since(chunk));
            if (step == SourceStore::Writer::Step::failed)
                fail("order");
            if (step == SourceStore::Writer::Step::done)
                break;
        }
        g_counting = false;
        const double ordered = ms_since(ordering), ordered_cpu = cpu_ms() - cpu;
        if (!writer->flip())
            fail("flip");
        writer.reset();
        const double full = file_mb(store_path);
        if (prune)
        {
            const auto started = Clock::now();
            if (!store.prune(job))
                fail("prune");
            pruned = ms_since(started);
        }
        spent = staged + ordered + pruned;
        if (full != 0)
            std::printf("    file %.1f MB before the prune, %.1f after\n", full,
                        file_mb(store_path));
        std::printf(
            "    stage %.0f, order %.0f (%.0f of it CPU; slowest chunk %.0f), prune %.0f ms; "
            "its own heap +%.2f MiB\n",
            staged, ordered, ordered_cpu, slowest, pruned,
            static_cast<double>(g_heap_peak - (std::size_t{1} << 30)) / 1048576.0);
        return spent;
    }

  private:
    Names &names_;
};

constexpr const char *kNames[] = {"live", "films", "series"};
// The file's pages leave the system's cache.
void go_cold(const std::string &path)
{
#ifdef __linux__
    const int file = ::open(path.c_str(), O_RDONLY);
    fsync(file);
    posix_fadvise(file, 0, 0, POSIX_FADV_DONTNEED);
    ::close(file);
#else
    (void)path;
#endif
}

// Per transaction, through every connection opened from now on.
struct Rows
{
    std::map<sqlite3 *, sqlite3_int64> begun;
    sqlite3_int64 most = 0;
};
Rows g_rows;
int count_rows(sqlite3 *db, char **, const sqlite3_api_routines *)
{
    return sqlite3_trace_v2(
        db, SQLITE_TRACE_STMT,
        [](unsigned, void *, void *statement, void *)
        {
            const std::string_view sql = sqlite3_sql(static_cast<sqlite3_stmt *>(statement));
            auto *owner = sqlite3_db_handle(static_cast<sqlite3_stmt *>(statement));
            const auto now = static_cast<sqlite3_int64>(sqlite3_total_changes(owner));
            if (sql.starts_with("BEGIN"))
                g_rows.begun[owner] = now;
            else if (sql.starts_with("COMMIT"))
                g_rows.most = std::max(g_rows.most, now - g_rows.begun[owner]);
            return 0;
        },
        nullptr);
}

struct Timing
{
    double cold, warm, worst;
};
Timing time_read(const std::string &path, std::uint64_t source,
                 const std::function<bool(const SourceStore &, Job &)> &read)
{
    Job job;
    double cold = 0;
    for (int i = 0; i < 5; ++i)
    {
        go_cold(path);
        const auto store = SourceStore::open(path, source, Role::reader, job);
        const auto started = Clock::now();
        if (!store || !read(*store, job))
            fail("cold read");
        cold += ms_since(started) / 5;
    }
    const auto store = SourceStore::open(path, source, Role::reader, job);
    (void)read(*store, job);
    double warm = 0, worst = 0;
    for (int i = 0; i < 20; ++i)
    {
        const auto started = Clock::now();
        if (!read(*store, job))
            fail("warm read");
        const double took = ms_since(started);
        warm += took / 20;
        worst = std::max(worst, took);
    }
    return {cold, warm, worst};
}
void print(const char *what, const Timing &timing)
{
    std::printf("  %-46s cold %7.2f  warm %7.2f  worst warm %7.2f ms\n", what, timing.cold,
                timing.warm, timing.worst);
}

void bench_reads(const std::string &path, std::uint64_t source,
                 const std::map<std::string, unsigned> &prefixes)
{
    const auto common =
        std::max_element(prefixes.begin(), prefixes.end(),
                         [](const auto &a, const auto &b) { return a.second < b.second; });
    std::printf("reads (common prefix: %u words start so)\n", common->second);
    const auto ok = [](const auto &page) { return page.state == Read::ok && !page.rows.empty(); };
    print("films, first page", time_read(path, source, [&](const auto &store, Job &job)
                                         { return ok(store.titles(job, {})); }));
    print("films, a letter in the middle",
          time_read(path, source, [&](const auto &store, Job &job)
                    { return ok(store.titles(job, {}, Key::at_letter("m"))); }));
    print("films, one category", time_read(path, source, [&](const auto &store, Job &job)
                                           { return ok(store.titles(job, {Kind::movies, 3})); }));
    print("films, one category, newest",
          time_read(path, source, [&](const auto &store, Job &job)
                    { return ok(store.titles(job, {Kind::movies, 3, true})); }));
    print("films, a letter, in one category",
          time_read(path, source,
                    [&](const auto &store, Job &job) {
                        return store.titles(job, {Kind::movies, 3}, Key::at_letter("m")).state ==
                               Read::ok;
                    }));
    print("channels", time_read(path, source, [&](const auto &store, Job &job)
                                { return ok(store.channels(job, {})); }));
    print("channels, one category by name",
          time_read(path, source, [&](const auto &store, Job &job)
                    { return ok(store.channels(job, {3, true})); }));
    for (const bool norm : {false, true})
        print(norm ? "films, all by norm" : "films, all by TMDB id",
              time_read(path, source,
                        [&](const auto &store, Job &job)
                        {
                            auto cursor =
                                norm ? store.by_norm(Kind::movies) : store.by_tmdb(Kind::movies);
                            std::vector<SourceStore::Cursor::Item> items;
                            do
                                items.clear();
                            while (cursor.next(job, &items) == Read::ok && !items.empty());
                            return true;
                        }));
    print("channels, one category", time_read(path, source, [&](const auto &store, Job &job)
                                              { return ok(store.channels(job, {3})); }));
    const std::string three = common->first;
    const auto both = three + " bra", letters = three.substr(0, 2);
    print("search, common 3 letters",
          time_read(path, source, [&](const auto &store, Job &job)
                    { return ok(store.search(job, three, kAllKinds)); }));
    print("search, common 3 letters and another",
          time_read(path, source, [&](const auto &store, Job &job)
                    { return store.search(job, both, kAllKinds).state == Read::ok; }));
    print("search, 2 letters", time_read(path, source, [&](const auto &store, Job &job)
                                         { return ok(store.search(job, letters, kAllKinds)); }));
    print("count, common 3 letters",
          time_read(path, source, [&](const auto &store, Job &job)
                    { return store.count(job, three, kAllKinds).matches != 0; }));
}

// Pages asked for as the app will, refused ones again after 100 ms, 20 times at most.
void bench_retries(const std::string &path, std::uint64_t source, Names &names, unsigned films)
{
    std::atomic<bool> done{false};
    std::vector<double> waits;
    unsigned given_up = 0, refused = 0;
    std::thread reader(
        [&]
        {
            Job job;
            std::unique_ptr<SourceStore> store;
            while (!store && !done)
                store = SourceStore::open(path, source, Role::reader, job);
            while (!done)
            {
                const auto started = Clock::now();
                int tries = 1;
                while (store->titles(job, {}).state == Read::busy && tries <= 20)
                {
                    ++tries;
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
                refused += tries > 1;
                given_up += tries > 20;
                waits.push_back(ms_since(started));
                std::this_thread::sleep_for(std::chrono::milliseconds(37));
            }
        });
    double saved = 0;
    {
        Job job;
        const auto store = SourceStore::open(path, source, Role::writer, job);
        saved = Source(names).save(*store, Kind::movies, films, job);
    }
    done = true;
    reader.join();
    std::sort(waits.begin(), waits.end());
    std::printf("pages asked for during a film save of %.0f ms, again after 100 ms: %zu pages, %u "
                "refused at first, %u given up; median %.1f, 95%% %.1f, longest %.1f ms\n",
                saved, waits.size(), refused, given_up, waits[waits.size() / 2],
                waits[waits.size() * 95 / 100], waits.back());
}

// A page read every millisecond while the films are saved again: when is it refused?
void bench_busy(const std::string &path, std::uint64_t source, Names &names, unsigned films)
{
    std::atomic<bool> done{false};
    double saved = 0;
    std::vector<double> spans;
    unsigned reads = 0, refused = 0;
    std::thread reader(
        [&]
        {
            Job job;
            std::unique_ptr<SourceStore> store;
            while (!store && !done)
                store = SourceStore::open(path, source, Role::reader, job);
            Clock::time_point since;
            bool busy = false;
            while (!done)
            {
                const auto page = store->titles(job, {});
                ++reads;
                if (page.state == Read::busy)
                {
                    ++refused;
                    if (!busy)
                        since = Clock::now();
                    busy = true;
                }
                else if (page.state != Read::ok)
                    fail("read during a save");
                else if (busy)
                {
                    spans.push_back(ms_since(since));
                    busy = false;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
    {
        Job job;
        const auto store = SourceStore::open(path, source, Role::writer, job);
        saved = Source(names).save(*store, Kind::movies, films, job);
    }
    done = true;
    reader.join();
    std::sort(spans.begin(), spans.end());
    double total = 0;
    for (const double span : spans)
        total += span;
    std::printf(
        "reader during a film save of %.0f ms: %u reads, %u refused; shut out %zu times, "
        "%.0f ms in all, median %.1f, 95%% %.1f, longest %.1f ms\n",
        saved, reads, refused, spans.size(), total, spans.empty() ? 0 : spans[spans.size() / 2],
        spans.empty() ? 0 : spans[spans.size() * 95 / 100], spans.empty() ? 0 : spans.back());
}

// Builds the sources, one file each; prints time, peaks and growth list by list.
void build(const std::vector<std::string> &paths, const Size &size, Names &names,
           std::map<std::string, unsigned> *prefixes)
{
    for (std::size_t at = 0; at < paths.size(); ++at)
    {
        Job job;
        // The peaks count from before the file is open.
        const double resident = status_mb("VmRSS:");
        const auto used = sqlite3_memory_used();
        const auto store = SourceStore::open(paths[at], at + 1, Role::writer, job);
        if (!store)
            fail("open");
        const unsigned rows[] = {size.channels, size.films, size.series};
        for (const auto kind : {Kind::live, Kind::movies, Kind::series})
        {
            const auto count = rows[static_cast<unsigned>(kind)];
            const double before = file_mb(paths[at]);
            sqlite3_memory_highwater(1);
            reset_peak();
            const double took = Source(names).save(*store, kind, count, job, prefixes);
            std::printf("  %-6s %6u rows %7.0f ms; SQLite peak +%.2f MiB, process peak +%.1f MiB; "
                        "file +%.1f MB\n",
                        kNames[static_cast<unsigned>(kind)], count, took,
                        static_cast<double>(sqlite3_memory_highwater(0) - used) / 1048576.0,
                        status_mb("VmHWM:") - resident, file_mb(paths[at]) - before);
        }
        std::printf("  file %.1f MB\n", file_mb(paths[at]));
    }
}
// What each table and index takes, without the free pages.
void sizes(const std::string &path)
{
    sqlite3 *db = nullptr;
    sqlite3_open(path.c_str(), &db);
    sqlite3_exec(
        db,
        "SELECT name,sum(pgsize) FROM dbstat GROUP BY name HAVING sum(pgsize)>1000000 "
        "UNION ALL SELECT '(free pages)',freelist_count*page_size FROM pragma_freelist_count,"
        "pragma_page_size",
        [](void *, int, char **values, char **)
        {
            std::printf("  %-16s %6.1f MB\n", values[0], std::atof(values[1]) / 1e6);
            return 0;
        },
        nullptr, nullptr);
    sqlite3_close(db);
}
} // namespace

// Only the thread that saves, and only while it does.
void count_heap(void *block, bool taken)
{
    if (!g_counting || block == nullptr)
        return;
    const auto size = malloc_usable_size(block);
    g_heap = taken ? g_heap + size : g_heap - size;
    if (g_heap < std::size_t{1} << 40) // blocks from before are given back too
        g_heap_peak = std::max(g_heap_peak, g_heap);
}

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    const std::string folder = argc > 1 ? argv[1] : "/tmp";
    const Size s1 = {55000, 203000, 46000};
    Names names;
    const std::string one = folder + "/store-one.sqlite3";
    std::printf("SQLite %s\none source\n", sqlite3_libversion());
    std::map<std::string, unsigned> prefixes;
    build({one}, s1, names, &prefixes);
    sizes(one);
    bench_reads(one, 1, prefixes);
    {
        Job job;
        const auto used = sqlite3_memory_used();
        const auto store = SourceStore::open(one, 1, Role::reader, job);
        Key at;
        for (int i = 0; i < 200; ++i)
            at = store->titles(job, {}, at).next;
        (void)store->search(job, "bra", kAllKinds);
        (void)store->channels(job, {});
        std::printf("reader connection: %.2f MiB\n",
                    static_cast<double>(sqlite3_memory_used() - used) / 1048576.0);
    }
    {
        Job job;
        const auto store = SourceStore::open(one, 1, Role::reader, job);
        const auto page = [&]
        {
            const auto started = Clock::now();
            if (store->titles(job, {}).state != Read::ok)
                fail("page");
            return ms_since(started);
        };
        auto all = store->by_tmdb(Kind::movies); // fills its cache
        std::vector<SourceStore::Cursor::Item> items;
        for (std::size_t before = 1; before != items.size();)
        {
            before = items.size();
            if (all.next(job, &items) != Read::ok)
                fail("cursor");
        }
        (void)page();
        const double warm = page();
        const auto held = sqlite3_memory_used();
        store->rest();
        const auto left = sqlite3_memory_used();
        const double after = page();
        std::printf("an idle reader gives back %.2f MiB; the next page %.2f ms, warm %.2f\n",
                    static_cast<double>(held - left) / 1048576.0, after, warm);
    }
    if (argc > 2) // a quick look
    {
        bench_busy(one, 1, names, s1.films);
        bench_retries(one, 1, names, s1.films);
        std::filesystem::remove(one);
        return 0;
    }
    {
        std::printf("the films saved again, and again\n");
        store_path = one;
        Job job;
        const auto store = SourceStore::open(one, 1, Role::writer, job);
        for (int round = 2; round <= 4; ++round)
        {
            const double took = Source(names).save(*store, Kind::movies, s1.films, job);
            std::printf("  films %7.0f ms; file %.1f MB\n", took, file_mb(one));
        }
        store_path.clear();
    }
    bench_busy(one, 1, names, s1.films);
    bench_retries(one, 1, names, s1.films);
    {
        sqlite3_auto_extension(reinterpret_cast<void (*)()>(count_rows));
        io_vfs::Scope io;
        const std::string counted = folder + "/store-counted.sqlite3";
        for (const auto kind : {Kind::live, Kind::movies, Kind::movies})
        {
            Job job;
            g_rows = {};
            io_vfs::counts = {};
            const auto store = SourceStore::open(counted, 1, Role::writer, job);
            Source(names).save(*store, kind, kind == Kind::live ? s1.channels : s1.films, job);
            const auto &c = io_vfs::counts;
            std::printf("%s: most rows in one transaction, words and all: %lld; %.0f MB written "
                        "in %llu writes, %.0f MB read, %llu syncs; file %.1f MB\n",
                        kNames[static_cast<unsigned>(kind)], static_cast<long long>(g_rows.most),
                        static_cast<double>(c.written) / 1e6,
                        static_cast<unsigned long long>(c.writes),
                        static_cast<double>(c.read) / 1e6, static_cast<unsigned long long>(c.syncs),
                        file_mb(counted));
        }
        sqlite3_cancel_auto_extension(reinterpret_cast<void (*)()>(count_rows));
        std::filesystem::remove(counted);
    }
    for (const bool cold : {true, false}) // others wait for it: kCheckWaitsMs
    {
        sqlite3 *db = nullptr;
        sqlite3_open(one.c_str(), &db);
        sqlite3_exec(db, "UPDATE meta SET value=0 WHERE key='clean'", nullptr, nullptr, nullptr);
        sqlite3_close(db);
        if (cold)
            go_cold(one);
        Job job;
        const auto started = Clock::now();
        if (!SourceStore::open(one, 1, Role::reader, job))
            fail("open");
        std::printf("opening a file that was not closed, %s: %.0f ms\n", cold ? "cold" : "warm",
                    ms_since(started));
    }
    std::filesystem::remove(one);

    std::printf("the same over three sources\n");
    std::vector<std::string> paths;
    for (int i = 0; i < 3; ++i)
        paths.push_back(folder + "/store-" + std::to_string(i) + ".sqlite3");
    const Size third = {s1.channels / 3, s1.films / 3, s1.series / 3};
    build(paths, third, names, nullptr);
    paths.push_back(folder + "/store-3.sqlite3"); // a fourth, for the search
    {
        Job job;
        const auto store = SourceStore::open(paths[3], 4, Role::writer, job);
        Source(names).save(*store, Kind::movies, third.films, job);
    }
    const auto common =
        std::max_element(prefixes.begin(), prefixes.end(),
                         [](const auto &a, const auto &b) { return a.second < b.second; });
    const std::string words = common->first;
    for (const bool cold : {true, false})
    {
        Job job;
        std::vector<std::unique_ptr<SourceStore>> stores;
        for (std::size_t i = 0; i < paths.size(); ++i)
        {
            go_cold(paths[i]);
            stores.push_back(SourceStore::open(paths[i], i + 1, Role::reader, job));
            if (!cold)
                (void)stores[i]->search(job, words, kAllKinds);
        }
        const auto started = Clock::now();
        for (const auto &store : stores)
            if (store->search(job, words, kAllKinds).state != Read::ok)
                fail("search");
        std::printf("search, common 3 letters, 4 sources one after another, %s: %.2f ms\n",
                    cold ? "cold" : "warm", ms_since(started));
    }
    for (const auto &path : paths)
        std::filesystem::remove(path);
    return 0;
}
