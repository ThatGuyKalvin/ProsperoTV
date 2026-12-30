// ProsperoTV - The UI thread never waits, and tests hold jobs where they choose.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "host_platform.hpp"
#include "iptv_catalog.h"
#include "iptv_store.h"
#include "iptv_xtream.h"
#include "host_preview.hpp"
#include "tv/diag.hpp"
#include "tv/guide.hpp"
#include "tv/model.hpp"
#include "tv/recording.hpp"
#include "tv/source_check.hpp"
#include "tv/platform.hpp"
#include "tv/workers.hpp"
#include "ui_thread_check.hpp"
#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace
{
using ptv::jobs::Block;

bool soon(const std::function<bool()> &done,
          std::chrono::milliseconds within = std::chrono::seconds(5))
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

std::vector<Block> taken()
{
    std::vector<Block> what;
    for (const auto &violation : ptv::jobs::take_violations())
        what.push_back(violation.what);
    return what;
}

class UiThread : public UiThreadChecked
{
};

TEST_F(UiThread, AJoinOnTheUiThreadIsReported)
{
    std::atomic<bool> ended{false};
    void *thread = ptv::platform::thread_start(
        [](void *flag) -> void *
        {
            static_cast<std::atomic<bool> *>(flag)->store(true);
            return nullptr;
        },
        &ended, 256u * 1024u, "ptv-test");
    ASSERT_NE(thread, nullptr);
    ASSERT_TRUE(soon([&] { return ended.load(); }));
    EXPECT_EQ(ptv::platform::thread_join(thread), 0); // ended: still a join
    EXPECT_EQ(taken(), std::vector<Block>{Block::join});
}

TEST_F(UiThread, ASleepOnTheUiThreadIsReported)
{
    ptv::platform::sleep_ms(1);
    const auto violations = ptv::jobs::take_violations();
    ASSERT_EQ(violations.size(), 1u);
    EXPECT_EQ(violations[0].what, Block::sleep);
    EXPECT_EQ(violations[0].site, "sleep_ms");
    EXPECT_NE(violations[0].callers.find("ptv::platform::sleep_ms"), std::string::npos)
        << violations[0].callers;
}

TEST_F(UiThread, AGateWaitIsReported)
{
    ptv::CacheGate gate;
    const auto turn = gate.queue("list");
    EXPECT_TRUE(gate.wait("list", turn, [] { return false; })); // first in line: no wait at all
    gate.release("list");
    gate.wait_until_free("list");
    EXPECT_EQ(taken(), (std::vector<Block>{Block::wait_turn, Block::wait_free}));
}

TEST_F(UiThread, WorkersAreNeverReported)
{
    std::thread worker(
        []
        {
            ptv::platform::sleep_ms(1);
            const ptv::jobs::DiskScope disk(ptv::jobs::Disk::bulk, "worker");
            void *thread = ptv::platform::thread_start([](void *) -> void * { return nullptr; },
                                                       nullptr, 256u * 1024u, "ptv-test");
            ptv::platform::thread_join(thread);
            EXPECT_FALSE(ptv::jobs::on_ui_thread());
        });
    worker.join();
    EXPECT_TRUE(ptv::jobs::on_ui_thread());
    EXPECT_TRUE(taken().empty());
}

TEST_F(UiThread, AllowBlockingAndKnownStallDoNotFail)
{
    {
        const ptv::jobs::AllowBlocking teardown("test");
        ptv::platform::sleep_ms(1);
        const ptv::jobs::KnownStall inside("test: known inside allowed");
        ptv::platform::sleep_ms(1);
    }
    {
        const ptv::jobs::KnownStall known("test: known");
        ptv::platform::sleep_ms(1);
        const ptv::jobs::DiskScope disk(ptv::jobs::Disk::bulk, "test");
    }
    EXPECT_TRUE(taken().empty());
    const auto seen = ptv::jobs::known_stalls_seen();
    EXPECT_NE(std::find(seen.begin(), seen.end(), "test: known"), seen.end());
    // Teardown is allowed, not a stall left to fix.
    EXPECT_EQ(std::find(seen.begin(), seen.end(), "test: known inside allowed"), seen.end());
    ptv::platform::sleep_ms(1); // the scopes are closed
    EXPECT_EQ(taken(), std::vector<Block>{Block::sleep});
}

std::vector<std::string> g_lines;

TEST_F(UiThread, ABulkDiskScopeIsReportedAndASmallOneOnlyTimed)
{
    g_lines.clear();
    const auto before = ptv::diag::set_log([](const char *line) { g_lines.emplace_back(line); });
    {
        const ptv::jobs::DiskScope disk(ptv::jobs::Disk::small, "test small");
        std::this_thread::sleep_for(std::chrono::milliseconds(30)); // well over 8 ms
    }
    EXPECT_TRUE(taken().empty());
    {
        const ptv::jobs::DiskScope disk(ptv::jobs::Disk::bulk, "test bulk");
    }
    ptv::diag::set_log(before);
    const auto violations = ptv::jobs::take_violations();
    ASSERT_EQ(violations.size(), 1u);
    EXPECT_EQ(violations[0].what, Block::disk_bulk);
    EXPECT_EQ(violations[0].site, "test bulk");
    EXPECT_TRUE(std::any_of(g_lines.begin(), g_lines.end(), [](const std::string &line)
                            { return line.starts_with("[slow] disk site=test small "); }));
}

// A fixture whose member waits as it goes: after every test body and TearDown.
struct SleepsWhenDestroyed
{
    ~SleepsWhenDestroyed()
    {
        ptv::platform::sleep_ms(1);
    }
};
class FixtureWithAMember : public UiThreadChecked
{
  public:
    void TestBody() override
    {
    }
    SleepsWhenDestroyed member;
};

TEST_F(UiThread, AViolationInAMemberDestructorFailsTheTest)
{
    // The inner fixture takes every violation and leaves Mode::log: keep this test's own.
    const auto mode = ptv::jobs::mode();
    const auto earlier = ptv::jobs::take_violations();
    EXPECT_NONFATAL_FAILURE(
        { FixtureWithAMember fixture; }, "the UI thread waited: sleep at sleep_ms");
    ptv::jobs::set_mode(mode);
    for (const auto &violation : earlier)
        ADD_FAILURE() << "the UI thread waited: " << ptv::jobs::name(violation.what) << " at "
                      << violation.site;
}

// O1: of the menu's disk work only the source switch's reads are left on the UI thread (L4):
// a source chosen, a refresh taken in, back from playback, and the channel history (§6, pinned
// until L4's single library writer). The guide, the counts, another source's recording, the USB
// scan and the check results are jobs'.
TEST_F(UiThread, OnlyTheSourceSwitchStallsAreLeft)
{
    host::reset();
    char pattern[] = "/tmp/prosperotv-stalls-XXXXXX";
    const std::string dir = mkdtemp(pattern);
    host::set_network(true, "");
    const iptv::XtreamCredentials first{"https://provider.invalid", "user", "pass"};
    const iptv::XtreamCredentials second{"https://second.invalid", "user", "pass"};
    int number = 0;
    const auto respond =
        [&](const iptv::XtreamCredentials &account, std::string_view action, std::string_view body)
    {
        std::string url;
        ASSERT_TRUE(iptv::BuildXtreamApiUrl(account, action, &url));
        const auto path = dir + "/response" + std::to_string(number++);
        std::ofstream(path, std::ios::binary) << body;
        host::set_network_response(url, path);
    };
    const auto kind = iptv::SourceKind::Xtream;
    std::string channel;
    for (const auto &[row, account] : {std::pair{3, first}, std::pair{6, second}})
    {
        respond(account, "", R"({"user_info":{"auth":1}})");
        respond(account, "get_live_categories", "[]");
        respond(account, "get_live_streams", R"([{"stream_id":1,"name":"Channel one"}])");
        respond(account, "get_vod_categories", "[]");
        respond(account, "get_vod_streams", "[]");
        respond(account, "get_series_categories", "[]");
        respond(account, "get_series", "[]");
        const auto live =
            iptv::ParseExtendedM3u("#EXTM3U\n#EXTINF:-1,Channel one\nhttps://stream.invalid/1.ts\n",
                                   iptv::XtreamSourceId(account));
        ASSERT_EQ(iptv::SaveCatalog(ptv::SourcePaths::of(dir, row, kind).catalog, live),
                  iptv::StoreStatus::ok);
        if (row == 6)
            channel = live[0].id;
    }
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ptv::SavedSource one{3,
                             2,
                             "One",
                             first.server_url,
                             first.username,
                             first.password,
                             {},
                             ptv::RefreshSchedule::manual};
        ptv::SavedSource two{6,
                             2,
                             "Two",
                             second.server_url,
                             second.username,
                             second.password,
                             {},
                             ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&one));
        ASSERT_TRUE(library.save_source(&two));
        ASSERT_TRUE(library.select_source(3));
    }
    // A recording of the other source's channel, on a drive that is not there.
    const auto now = static_cast<std::uint64_t>(std::time(nullptr));
    host::set_unix_time(now);
    {
        ptv::ProgrammeJobs jobs;
        ASSERT_TRUE(jobs.open(dir + "/prosperotv-programmes.sqlite3"));
        ptv::ProgrammeJob job;
        job.source = 6;
        job.channel = channel;
        job.title = "Programme";
        job.start = static_cast<std::int64_t>(now) + 100;
        job.end = job.start + 60;
        job.recording = true;
        job.drive = dir + "/mnt/usb0";
        ASSERT_TRUE(jobs.save(job));
    }
    host::set_preview_probe(static_cast<int>(ptv::ProbeOutcome::missing), 404);
    std::vector<std::string> sites;
    ptv::jobs::watch_known_stalls(&sites);
    {
        ptv::Model model(dir);
        model.set_usb_root(dir + "/mnt");
        const auto until = [&](const std::function<bool()> &done)
        {
            return soon(
                [&]
                {
                    model.poll();
                    return done();
                },
                std::chrono::seconds(10));
        };
        const auto idle = [&]
        { return !model.refreshing() && !model.guide_refreshing() && !model.reading(); };
        ASSERT_TRUE(model.open()); // the list chosen: load_cache
        ASSERT_TRUE(until(idle));
        model.toggle_source_check();
        ASSERT_TRUE(until([&] { return !model.checking_source() && idle(); }));
        host::set_unix_time(now + 101);
        ASSERT_TRUE(until([&] { return model.programme_jobs().front().state != 0 && idle(); }));
        model.close();
        ASSERT_TRUE(soon([&] { return model.settle(); }));
        ASSERT_TRUE(model.open()); // back from playback: Model::open reads
        ASSERT_TRUE(until(idle));
        model.refresh(); // taken in: refresh adopt reads
        ASSERT_TRUE(until(idle));
        model.use_saved_source(6); // load_cache
        ASSERT_TRUE(until(idle));
        model.close();
        ASSERT_TRUE(soon([&] { return model.settle(); }));
    }
    ptv::jobs::watch_known_stalls(nullptr);
    std::sort(sites.begin(), sites.end());
    EXPECT_EQ(sites, (std::vector<std::string>{"Model::open reads", "load_cache",
                                               "observe_channels", "refresh adopt reads"}));
    host::reset();
    std::filesystem::remove_all(dir);
}

TEST(UiThreadDeathTest, AnAbortWritesItsLineAndRunsTheHookFirst)
{
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_DEATH(
        {
            ptv::jobs::set_before_abort([] { std::fputs("before abort ran\n", stderr); });
            ptv::jobs::mark_ui_thread();
            ptv::jobs::set_mode(ptv::jobs::Mode::abort);
            ptv::platform::sleep_ms(1);
        },
        "\\[stall\\] ABORT what=sleep site=sleep_ms(.|\n)*before abort ran");
}

class JobHolds : public ::testing::Test
{
  protected:
    void TearDown() override
    {
        host::reset();
    }
    // A job's thread; whatever still holds it is let go first, so a failure never hangs.
    struct Job
    {
        std::thread thread;
        ~Job()
        {
            host::release_workers();
            thread.join();
        }
    };
    // A job that passes `point` once, then says it went on.
    struct Pass
    {
        std::atomic<bool> passed{false};
        Job job;
        Pass(const char *name, const char *point, std::uint64_t id = 0,
             const std::atomic<bool> *cancelled = nullptr)
            : job{std::thread(
                  [=, this]
                  {
                      ptv::jobs::checkpoint(name, point, id, cancelled);
                      passed.store(true);
                  })}
        {
        }
    };
};

TEST_F(JobHolds, TwoHoldsInTwoJobsAtOnce)
{
    const auto first = host::hold({"ptv-a", "save.begin"});
    const auto second = host::hold({"ptv-b", "save.begin"});
    Pass a("ptv-a", "save.begin"), b("ptv-b", "save.begin");
    ASSERT_TRUE(soon([&] { return host::held(first) && host::held(second); }));
    host::release(first);
    ASSERT_TRUE(soon([&] { return a.passed.load(); }));
    EXPECT_FALSE(b.passed.load());
    EXPECT_TRUE(host::held(second));
    host::release(second);
    EXPECT_TRUE(soon([&] { return b.passed.load(); }));
}

TEST_F(JobHolds, AHoldByInstanceLetsTheOtherRun)
{
    const auto hold = host::hold({"ptv-a", "start", 2});
    Pass one("ptv-a", "start", 1);
    ASSERT_TRUE(soon([&] { return one.passed.load(); }));
    EXPECT_FALSE(host::held(hold));
    Pass two("ptv-a", "start", 2);
    ASSERT_TRUE(soon([&] { return host::held(hold); }));
    EXPECT_FALSE(two.passed.load());
    host::release(hold);
    EXPECT_TRUE(soon([&] { return two.passed.load(); }));
}

TEST_F(JobHolds, SkipLetsTheFirstPassesGo)
{
    host::Hold spec{"ptv-a", "batch"};
    spec.skip = 2;
    const auto hold = host::hold(spec);
    std::atomic<int> passes{0};
    {
        const Job job{std::thread(
            [&]
            {
                for (int i = 0; i < 4; ++i)
                {
                    ptv::jobs::checkpoint("ptv-a", "batch");
                    passes.fetch_add(1);
                }
            })};
        ASSERT_TRUE(soon([&] { return host::held(hold); }));
        EXPECT_EQ(passes.load(), 2);
        host::release(hold);
        ASSERT_TRUE(soon([&] { return passes.load() == 4; })); // spent: the fourth goes by
    }
}

TEST_F(JobHolds, UntilCancelledEndsOnCancel)
{
    host::Hold spec{"ptv-a", "network.silent"};
    spec.until_cancelled = true;
    const auto hold = host::hold(spec);
    std::atomic<bool> cancelled{false};
    Pass job("ptv-a", "network.silent", 0, &cancelled);
    ASSERT_TRUE(soon([&] { return host::held(hold); }));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_FALSE(job.passed.load());
    cancelled.store(true);
    // At once: well before the hold's own five seconds are up.
    EXPECT_TRUE(soon([&] { return job.passed.load(); }, std::chrono::seconds(1)));
    EXPECT_FALSE(host::held(hold));
}

TEST_F(JobHolds, HoldWorkerStillWorks)
{
    host::hold_worker("ptv-held", host::HoldAt::start);
    std::atomic<bool> ran{false};
    void *thread = ptv::platform::thread_start(
        [](void *flag) -> void *
        {
            static_cast<std::atomic<bool> *>(flag)->store(true);
            return nullptr;
        },
        &ran, 256u * 1024u, "ptv-held");
    ASSERT_NE(thread, nullptr);
    ASSERT_TRUE(soon(host::worker_held));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_FALSE(ran.load());
    host::release_workers();
    EXPECT_TRUE(soon([&] { return ran.load(); }));
    const ptv::jobs::AllowBlocking test("test");
    ptv::platform::thread_join(thread);
    EXPECT_FALSE(host::worker_held());
}

// ---- the scheduler ----
using ptv::jobs::Admit;
using ptv::jobs::JobClass;

std::uintptr_t this_thread()
{
    return ptv::platform::current_thread();
}

// Thread ids come back once a thread has ended; this does not.
thread_local bool t_ran_a_job = false;

// A job whose body the test writes; it says where it ran and where its results went.
struct Fake : ptv::jobs::Job
{
    explicit Fake(JobClass job_class = JobClass::address_check, std::int64_t source = 0)
        : Job(job_class, source)
    {
    }
    std::function<void(Fake &)> body;
    int result = 0;
    std::atomic<bool> finished{false};
    std::atomic<std::uintptr_t> run_thread{0}, release_thread{0};
    std::atomic<int> releases{0};
    std::atomic<bool> released_where_run{false};
    void run() override
    {
        t_ran_a_job = true;
        run_thread.store(this_thread());
        if (body)
            body(*this);
        result = 42;
        finished.store(true);
    }
    void release_results() override
    {
        release_thread.store(this_thread());
        released_where_run.store(t_ran_a_job);
        releases.fetch_add(1);
    }
};

struct FakePolicy : ptv::jobs::Policy
{
    std::function<Admit(const ptv::jobs::Job &, const ptv::jobs::View &)> admits;
    std::function<std::uint32_t(const ptv::jobs::Job &)> orders;
    std::function<bool(const ptv::jobs::Job &)> cancels;
    Admit admit(const ptv::jobs::Job &job, const ptv::jobs::View &view) override
    {
        return admits ? admits(job, view) : Admit::start;
    }
    bool cancel_running(const ptv::jobs::Job &job, const ptv::jobs::View &) override
    {
        return cancels && cancels(job);
    }
    std::uint32_t order(const ptv::jobs::Job &job) const override
    {
        return orders ? orders(job) : 0u;
    }
};

class Scheduler : public UiThreadChecked
{
  protected:
    void SetUp() override
    {
        host::reset();
    }
    void TearDown() override
    {
        host::reset(); // lets go whatever a failed test still holds
        jobs.shutdown();
    }
    // The job is held at `point` of its body, by id.
    static std::shared_ptr<Fake> held_at(const char *point)
    {
        auto job = std::make_shared<Fake>();
        job->body = [point](Fake &self) { (void)self.checkpoint(point); };
        return job;
    }
    // True when `call` came back while `hold` still held; a call that waits is let go after a
    // second, so the test fails instead of hanging.
    static bool returns_while_held(unsigned hold, const std::function<void()> &call)
    {
        std::atomic<bool> finished{false}, let_go{false};
        std::thread watchdog(
            [&]
            {
                if (!soon([&] { return finished.load(); }, std::chrono::seconds(1)))
                {
                    let_go.store(true);
                    host::release(hold);
                }
            });
        call();
        finished.store(true);
        watchdog.join();
        return !let_go.load() && host::held(hold);
    }
    bool poll_until(const std::function<bool()> &done)
    {
        return soon(
            [&]
            {
                jobs.poll();
                return done();
            });
    }
    FakePolicy policy;
    ptv::jobs::Scheduler jobs{&policy};
};

TEST_F(Scheduler, CancelNeverWaits)
{
    auto job = held_at("network.transfer");
    const auto hold = host::hold({"iptv-probe", "network.transfer"});
    jobs.submit(job);
    ASSERT_TRUE(poll_until([&] { return host::held(hold); }));
    EXPECT_TRUE(returns_while_held(hold, [&] { jobs.cancel(job); }));
    EXPECT_TRUE(job->let_go());
    EXPECT_FALSE(job->ended());
    EXPECT_EQ(jobs.stats().stopping, 1u);
    host::release(hold);
    EXPECT_TRUE(soon([&] { return job->ended(); }));
}

TEST_F(Scheduler, PollNeverJoinsAndShutdownIsTheOnlyWait)
{
    const auto hold = host::hold({"iptv-probe", "network.transfer"});
    auto held = held_at("network.transfer");
    jobs.submit(held);
    std::vector<std::shared_ptr<Fake>> quick;
    for (int i = 0; i < 1000; ++i)
    {
        if (i % 50 == 0)
        {
            quick.push_back(std::make_shared<Fake>(JobClass::discovery));
            jobs.submit(quick.back());
        }
        jobs.poll();
        if (i % 50 == 49)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_TRUE(host::held(hold));
    EXPECT_TRUE(soon(
        [&]
        {
            jobs.poll();
            return std::all_of(quick.begin(), quick.end(),
                               [](const auto &job) { return job->ended(); });
        }));
    EXPECT_TRUE(ptv::jobs::take_violations().empty()); // ended threads are never joined
    std::thread later(
        [&]
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            host::release(hold);
        });
    jobs.shutdown(); // it waits, and is allowed to
    later.join();
    EXPECT_TRUE(held->ended());
    EXPECT_EQ(jobs.alive(), 0u);
    EXPECT_TRUE(ptv::jobs::take_violations().empty());
}

TEST_F(Scheduler, EndedIsSetOnlyAfterRunReturns)
{
    auto job = std::make_shared<Fake>();
    const auto hold = host::hold({"iptv-probe", "end", job->id()});
    jobs.submit(job);
    ASSERT_TRUE(poll_until([&] { return host::held(hold); }));
    EXPECT_TRUE(job->finished.load());
    EXPECT_EQ(job->result, 42);
    EXPECT_FALSE(job->ended());
    EXPECT_TRUE(job->running());
    host::release(hold);
    EXPECT_TRUE(soon([&] { return job->ended(); }));
}

TEST_F(Scheduler, ALetGoJobKeepsTheSlotUntilItLeaves)
{
    auto first = std::make_shared<Fake>();
    first->body = [](Fake &self)
    {
        (void)self.checkpoint("network.transfer");
        self.leave_network();
        (void)self.checkpoint("network.left");
    };
    const auto transfer = host::hold({"iptv-probe", "network.transfer", first->id()});
    const auto left = host::hold({"iptv-probe", "network.left", first->id()});
    jobs.submit(first);
    ASSERT_TRUE(poll_until([&] { return host::held(transfer); }));
    auto second = std::make_shared<Fake>();
    jobs.submit(second);
    jobs.cancel(first);
    for (int i = 0; i < 20; ++i)
        jobs.poll();
    EXPECT_TRUE(first->on_network());
    EXPECT_TRUE(second->queued()); // let go, it still holds the slot
    host::release(transfer);
    ASSERT_TRUE(soon([&] { return host::held(left); }));
    EXPECT_FALSE(first->on_network());
    EXPECT_TRUE(poll_until([&] { return second->ended(); }));
    EXPECT_TRUE(second->ran());
    host::release(left);
}

TEST_F(Scheduler, ACancelledQueuedJobEndsUnrun)
{
    policy.admits = [](const auto &, const auto &) { return Admit::wait; };
    auto job = std::make_shared<Fake>();
    jobs.submit(job);
    jobs.poll();
    EXPECT_TRUE(job->queued());
    jobs.cancel(job);
    EXPECT_TRUE(job->ended());
    EXPECT_FALSE(job->ran());
    EXPECT_FALSE(job->queued());
    EXPECT_EQ(jobs.stats().queued, 0u);
    EXPECT_EQ(jobs.alive(), 0u);
    EXPECT_TRUE(host::started_threads().empty());
}

TEST_F(Scheduler, RunNowAfterShutdownEndsUnrun)
{
    jobs.shutdown();
    auto job = std::make_shared<Fake>();
    jobs.run_now(job);
    EXPECT_TRUE(job->ended());
    EXPECT_FALSE(job->ran());
    EXPECT_EQ(jobs.alive(), 0u);
    EXPECT_TRUE(host::started_threads().empty());
}

// interrupt() with no prefix: only jobs with a file. One queued is refused as it is let in,
// as the libraries' begin() does.
struct Refusing : Fake
{
    using Fake::Fake;
    bool admitted() override
    {
        return !interrupted();
    }
};
TEST_F(Scheduler, InterruptingAllEndsOnlyTheJobsWithAFile)
{
    bool waiting = true;
    policy.admits = [&](const auto &job, const auto &)
    {
        return job.job_class() == JobClass::address_check ||
                       (waiting && job.job_class() == JobClass::list_read)
                   ? Admit::wait
                   : Admit::start;
    };
    const auto hold = host::hold({"ptv-search", "network.transfer"});
    auto discovery = std::make_shared<Fake>(JobClass::discovery);
    discovery->body = [](Fake &self) { (void)self.checkpoint("network.transfer"); };
    auto probe = std::make_shared<Fake>(JobClass::address_check);
    auto read = std::make_shared<Refusing>(JobClass::list_read);
    jobs.submit(discovery);
    ASSERT_TRUE(poll_until([&] { return host::held(hold); }));
    jobs.submit(probe);
    jobs.submit(read, {"/data/list.sqlite3"});
    jobs.poll();
    ASSERT_TRUE(probe->queued());
    ASSERT_TRUE(read->queued());
    jobs.interrupt();
    EXPECT_FALSE(discovery->interrupted());
    EXPECT_FALSE(probe->interrupted());
    EXPECT_TRUE(read->interrupted());
    waiting = false;
    EXPECT_TRUE(poll_until([&] { return read->ended(); }));
    EXPECT_FALSE(read->ran());
    host::release(hold);
    EXPECT_TRUE(poll_until([&] { return discovery->ended(); }));
    EXPECT_TRUE(discovery->ran());
    jobs.cancel(probe);
}

TEST_F(Scheduler, CancelsAreResentEveryPoll)
{
    auto job = held_at("network.transfer");
    const auto hold = host::hold({"iptv-probe", "network.transfer"});
    jobs.submit(job);
    ASSERT_TRUE(poll_until([&] { return host::held(hold); }));
    const auto before = host::cancels();
    jobs.cancel(job);
    EXPECT_EQ(host::cancels(), before + 1);
    for (int i = 0; i < 10; ++i)
        jobs.poll();
    EXPECT_EQ(host::cancels(), before + 11);
    host::release(hold);
    ASSERT_TRUE(soon([&] { return job->ended(); }));
    const auto ended = host::cancels();
    for (int i = 0; i < 10; ++i)
        jobs.poll();
    EXPECT_EQ(host::cancels(), ended); // off the network: no more
}

TEST_F(Scheduler, ReleaseResultsRunsOnTheWorkerWhenLetGo)
{
    auto kept = std::make_shared<Fake>();
    jobs.submit(kept);
    ASSERT_TRUE(poll_until([&] { return kept->ended(); }));
    EXPECT_EQ(kept->releases.load(), 0); // the owner reads them

    auto job = held_at("network.transfer");
    const auto hold = host::hold({"iptv-probe", "network.transfer"});
    jobs.submit(job);
    ASSERT_TRUE(poll_until([&] { return host::held(hold); }));
    jobs.cancel(job);
    host::release(hold);
    ASSERT_TRUE(soon([&] { return job->ended(); }));
    EXPECT_EQ(job->releases.load(), 1);
    EXPECT_TRUE(job->released_where_run.load());
    EXPECT_NE(job->release_thread.load(), this_thread());
}

TEST_F(Scheduler, CancellingAnEndedJobHandsItToTheFreeWorker)
{
    auto job = std::make_shared<Fake>();
    jobs.submit(job);
    ASSERT_TRUE(poll_until([&] { return job->ended(); }));
    jobs.cancel(job);
    ASSERT_TRUE(soon([&] { return job->releases.load() == 1; }));
    EXPECT_NE(job->release_thread.load(), this_thread());
    EXPECT_FALSE(job->released_where_run.load());
    const auto threads = host::started_threads();
    EXPECT_TRUE(std::any_of(threads.begin(), threads.end(),
                            [](const auto &thread) { return thread.name == "ptv-free"; }));
    EXPECT_TRUE(soon([&] { return !jobs.freeing() && jobs.alive() == 0; }));
}

// Something freed: where, and that it was.
struct Freed
{
    explicit Freed(std::atomic<std::uintptr_t> *where) : where(where)
    {
    }
    Freed(const Freed &) = delete;
    Freed &operator=(const Freed &) = delete;
    std::atomic<std::uintptr_t> *where;
    ~Freed()
    {
        where->store(this_thread());
    }
};

TEST_F(Scheduler, FreeWorkerStartsWithoutPollAndDuringClose)
{
    jobs.close();
    jobs.hold_admission(true);
    static std::atomic<std::uintptr_t> where; // outlives a failed test's item
    where.store(0);
    jobs.dispose(std::make_shared<Freed>(&where));
    EXPECT_TRUE(soon([&] { return where.load() != 0; })); // no poll()
    EXPECT_NE(where.load(), this_thread());
    EXPECT_TRUE(soon([&] { return !jobs.freeing() && jobs.alive() == 0; }));
}

TEST_F(Scheduler, NothingIsAdmittedWhileClosed)
{
    auto job = std::make_shared<Fake>();
    jobs.close();
    jobs.submit(job);
    for (int i = 0; i < 20; ++i)
        jobs.poll();
    EXPECT_TRUE(job->queued());
    jobs.open();
    jobs.hold_admission(true);
    for (int i = 0; i < 20; ++i)
        jobs.poll();
    EXPECT_TRUE(job->queued());
    EXPECT_TRUE(host::started_threads().empty());
    jobs.hold_admission(false);
    EXPECT_TRUE(poll_until([&] { return job->ended(); }));
    EXPECT_TRUE(job->ran());
}

TEST_F(Scheduler, RefreshesOfSeveralSourcesRunOneAtATimeInSourceOrder)
{
    const std::vector<std::int64_t> sources{7, 3, 5}; // the user's order
    policy.orders = [&](const ptv::jobs::Job &job)
    {
        return static_cast<std::uint32_t>(std::find(sources.begin(), sources.end(), job.source()) -
                                          sources.begin());
    };
    policy.admits = [](const ptv::jobs::Job &job, const ptv::jobs::View &view)
    {
        return job.job_class() != JobClass::channels ||
                       view.running(JobClass::channels) + view.stopping(JobClass::channels) == 0
                   ? Admit::start
                   : Admit::wait;
    };
    std::mutex mutex;
    std::vector<std::int64_t> began;
    std::atomic<int> at_once{0}, most{0};
    std::vector<std::shared_ptr<Fake>> refreshes;
    for (const std::int64_t source : {5, 3, 7})
    {
        auto job = std::make_shared<Fake>(JobClass::channels, source);
        job->body = [&](Fake &self)
        {
            const int now = at_once.fetch_add(1) + 1;
            most.store(std::max(most.load(), now));
            {
                const std::lock_guard lock(mutex);
                began.push_back(self.source());
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            at_once.fetch_sub(1);
        };
        refreshes.push_back(job);
        jobs.submit(job);
    }
    EXPECT_TRUE(poll_until(
        [&]
        {
            return std::all_of(refreshes.begin(), refreshes.end(),
                               [](const auto &job) { return job->ended(); });
        }));
    EXPECT_EQ(began, sources);
    EXPECT_EQ(most.load(), 1);
}

std::uint32_t by_source(const ptv::jobs::Job &job)
{
    return static_cast<std::uint32_t>(job.source());
}

// A job that says on which thread it was freed.
struct Watched : Fake
{
    Watched(JobClass job_class, std::atomic<std::uintptr_t> *where) : Fake(job_class), where(where)
    {
    }
    ~Watched() override
    {
        where->store(this_thread());
    }
    std::atomic<std::uintptr_t> *where;
};

// A job that ends while a pass admits frees no slot for a job after one the pass refused: by
// each count the policy reads. The pass held that job last, so it is freed on the free worker.
TEST_F(Scheduler, AJobEndingDuringAPassFreesNoSlotForALaterJob)
{
    using Gate = std::function<bool(const ptv::jobs::View &)>;
    struct Case
    {
        const char *name;
        bool let_go, one_at_a_time;
        Gate free;
    };
    const Case cases[] = {
        {"running", false, true,
         [](const ptv::jobs::View &view)
         { return view.running(JobClass::discovery) + view.stopping(JobClass::discovery) == 0; }},
        {"stopping_with", true, false,
         [](const ptv::jobs::View &view)
         { return view.stopping_with(&ptv::jobs::ClassInfo::big_results) == 0; }},
        {"touching", false, false,
         [](const ptv::jobs::View &view) { return view.touching("src/") == 0; }},
    };
    policy.orders = by_source;
    for (const auto &each : cases)
    {
        SCOPED_TRACE(each.name);
        static std::atomic<std::uintptr_t> where; // outlives a failed test's job
        where.store(0);
        unsigned hold = 0;
        {
            auto first = std::make_shared<Watched>(JobClass::discovery, &where);
            first->body = [](Fake &self) { (void)self.checkpoint("held"); };
            hold = host::hold({"ptv-search", "held", first->id()});
            jobs.submit(first, {"src/list"});
            ASSERT_TRUE(poll_until([&] { return host::held(hold); }));
            if (each.let_go)
                jobs.cancel(first);
        } // its thread has the last of it
        std::mutex mutex;
        std::vector<std::int64_t> began;
        const auto make = [&](std::int64_t source)
        {
            auto job = std::make_shared<Fake>(JobClass::discovery, source);
            job->body = [&](Fake &self)
            {
                const std::lock_guard lock(mutex);
                began.push_back(self.source());
            };
            return job;
        };
        const auto earlier = make(1), later = make(2);
        jobs.submit(later);
        jobs.submit(earlier);
        bool ended = false;
        policy.admits = [&](const ptv::jobs::Job &job, const ptv::jobs::View &view)
        {
            const bool free = each.free(view);
            if (&job == earlier.get() && hold != 0)
            {
                host::release(std::exchange(hold, 0));
                ended = soon([&] { return jobs.alive() == 0; }); // past its thread's job.reset()
            }
            return free ? Admit::start : Admit::wait;
        };
        jobs.poll();
        EXPECT_TRUE(ended);
        EXPECT_TRUE(earlier->queued());
        EXPECT_TRUE(later->queued());
        ASSERT_TRUE(soon([&] { return where.load() != 0; }));
        EXPECT_NE(where.load(), this_thread());
        EXPECT_TRUE(poll_until([&] { return earlier->ended() && later->ended(); }));
        if (each.one_at_a_time)
            EXPECT_EQ(began, (std::vector<std::int64_t>{1, 2}));
        policy.admits = nullptr;
        EXPECT_TRUE(soon([&] { return !jobs.freeing() && jobs.alive() == 0; }));
    }
}

// A job a pass starts and that ends before the pass does: the pass held it last, so it is freed
// on the free worker, never the UI thread.
TEST_F(Scheduler, AJobStartedAndEndedInOnePassIsFreedOnTheFreeWorker)
{
    static std::atomic<std::uintptr_t> where; // outlives a failed test's job
    where.store(0);
    policy.orders = by_source;
    jobs.submit(std::make_shared<Watched>(JobClass::counts, &where));
    const auto after = std::make_shared<Fake>(JobClass::counts, 1);
    jobs.submit(after);
    bool asked = false, ended = false;
    policy.admits = [&](const ptv::jobs::Job &job, const ptv::jobs::View &view)
    {
        if (&job == after.get() && !asked)
        {
            asked = true;
            EXPECT_EQ(view.running(JobClass::counts), 1u);
            ended = soon([&] { return jobs.alive() == 0; }); // past its thread's job.reset()
            EXPECT_EQ(where.load(), 0u); // the pass holds it still
            return Admit::wait;
        }
        return Admit::start;
    };
    jobs.poll();
    EXPECT_TRUE(asked);
    EXPECT_TRUE(ended);
    ASSERT_TRUE(soon([&] { return where.load() != 0; }));
    EXPECT_NE(where.load(), this_thread());
    EXPECT_TRUE(poll_until([&] { return after->ended(); }));
}

// A job that leaves the network during a pass leaves it to no job after one the pass refused;
// one the pass starts holds it for the rest of the pass.
TEST_F(Scheduler, AJobLeavingTheNetworkDuringAPassFreesItForNoLaterJob)
{
    policy.orders = by_source;
    auto first = std::make_shared<Fake>(JobClass::address_check, 0);
    first->body = [](Fake &self)
    {
        (void)self.checkpoint("on");
        self.leave_network();
        (void)self.checkpoint("off");
    };
    const auto on = host::hold({"iptv-probe", "on", first->id()});
    const auto off = host::hold({"iptv-probe", "off", first->id()});
    jobs.submit(first);
    ASSERT_TRUE(poll_until([&] { return host::held(on); }));
    const auto earlier = std::make_shared<Fake>(JobClass::address_check, 1);
    const auto later = std::make_shared<Fake>(JobClass::address_check, 2);
    jobs.submit(later);
    jobs.submit(earlier);
    bool asked = false, left = false;
    policy.admits = [&](const ptv::jobs::Job &job, const ptv::jobs::View &)
    {
        if (&job == later.get() && !asked)
        {
            asked = true;
            host::release(on);
            left = soon([&] { return host::held(off); });
        }
        return Admit::start;
    };
    jobs.poll();
    EXPECT_TRUE(left);
    EXPECT_FALSE(first->on_network());
    EXPECT_TRUE(earlier->queued());
    EXPECT_TRUE(later->queued());
    jobs.poll();
    EXPECT_FALSE(earlier->queued());
    EXPECT_TRUE(later->queued());
    host::release(off);
    EXPECT_TRUE(poll_until([&] { return first->ended() && earlier->ended() && later->ended(); }));
}

// What the free worker frees only once a test lets it.
struct HeldWhenFreed
{
    ~HeldWhenFreed()
    {
        ptv::jobs::checkpoint("test-free", "destroy");
    }
};

// The free worker ending during a pass lets no job in after one the pass refused for it.
TEST_F(Scheduler, FreeingEndingDuringAPassLetsNoLaterJobIn)
{
    policy.orders = by_source;
    for (const auto gate : {&ptv::jobs::View::freeing, &ptv::jobs::View::freeing_big})
    {
        const auto hold = host::hold({"test-free", "destroy"});
        jobs.dispose(std::make_shared<HeldWhenFreed>());
        ASSERT_TRUE(soon([&] { return host::held(hold); }));
        const auto earlier = std::make_shared<Fake>(JobClass::counts, 1);
        const auto later = std::make_shared<Fake>(JobClass::counts, 2);
        jobs.submit(later);
        jobs.submit(earlier);
        bool asked = false, freed = false;
        policy.admits = [&](const ptv::jobs::Job &job, const ptv::jobs::View &view)
        {
            const auto verdict = (view.*gate)() ? Admit::wait : Admit::start;
            if (&job == earlier.get() && !asked)
            {
                asked = true;
                host::release(hold);
                freed = soon([&] { return !jobs.freeing(); });
            }
            return verdict;
        };
        jobs.poll();
        EXPECT_TRUE(freed);
        EXPECT_TRUE(earlier->queued());
        EXPECT_TRUE(later->queued());
        EXPECT_TRUE(poll_until([&] { return earlier->ended() && later->ended(); }));
        policy.admits = nullptr;
    }
}

TEST_F(Scheduler, StackAndNameComeFromTheClassTable)
{
    auto probe = std::make_shared<Fake>(JobClass::address_check);
    auto search = std::make_shared<Fake>(JobClass::discovery);
    jobs.submit(probe);
    jobs.submit(search);
    ASSERT_TRUE(poll_until([&] { return probe->ended() && search->ended(); }));
    jobs.dispose(std::make_shared<int>(1));
    ASSERT_TRUE(soon([&] { return jobs.alive() == 0; }));
    const auto threads = host::started_threads();
    const auto started = [&](const std::string &name, std::size_t stack)
    {
        return std::any_of(threads.begin(), threads.end(), [&](const auto &thread)
                           { return thread.name == name && thread.stack_bytes == stack; });
    };
    EXPECT_TRUE(started("iptv-probe", 512u * 1024u));
    EXPECT_TRUE(started("ptv-search", 512u * 1024u));
    EXPECT_TRUE(started("ptv-free", 256u * 1024u));
    EXPECT_EQ(ptv::jobs::info(JobClass::channels).stack_bytes, 4u * 1024u * 1024u);
    EXPECT_STREQ(ptv::jobs::info(JobClass::channels).name, "iptv-catalog");
}

TEST_F(Scheduler, ADetachFailureIsJoinedAtShutdown)
{
    host::fail_next_detach();
    auto job = std::make_shared<Fake>();
    jobs.submit(job);
    ASSERT_TRUE(poll_until([&] { return job->ended(); }));
    EXPECT_EQ(host::joins(), 0u);
    jobs.shutdown();
    EXPECT_EQ(host::joins(), 1u);
    EXPECT_TRUE(ptv::jobs::take_violations().empty());
}

// A job that frees what it holds as it goes: it is alive until then.
struct Leaky : ptv::jobs::Job
{
    Leaky() : Job(JobClass::address_check)
    {
    }
    ~Leaky() override
    {
        ptv::jobs::checkpoint("iptv-probe", "destroy");
        kept.reset();
    }
    void run() override
    {
        kept = std::make_unique<Resource>(*this); // still held as run() returns
    }
    std::unique_ptr<Resource> kept;
};

class Jobs : public Scheduler
{
};

TEST_F(Jobs, AliveStaysAboveZeroUntilResourcesAreReleased)
{
    g_lines.clear();
    const auto before = ptv::diag::set_log([](const char *line) { g_lines.emplace_back(line); });
    const auto hold = host::hold({"iptv-probe", "destroy"});
    unsigned start = 0;
    {
        auto job = std::make_shared<Leaky>();
        start = host::hold({"iptv-probe", "start", job->id()});
        jobs.submit(job);
        jobs.poll();
        ASSERT_TRUE(soon([&] { return host::held(start); }));
    } // its thread has the last of it before run() even begins
    host::release(start);
    ASSERT_TRUE(soon([&] { return host::held(hold); }));
    EXPECT_EQ(jobs.alive(), 1u); // ~Job runs before the count goes down
    host::release(hold);
    EXPECT_TRUE(soon([&] { return jobs.alive() == 0; }));
    ptv::diag::set_log(before);
    EXPECT_TRUE(
        std::any_of(g_lines.begin(), g_lines.end(), [](const std::string &line)
                    { return line.starts_with("[jobs] iptv-probe ended its run holding 1"); }));
}

// What a let-go download keeps after release_results() is small: its list, its index and its
// guide are freed on its thread, so a ~Job that slips onto the UI thread frees nothing big.
TEST_F(Jobs, ALetGoRefreshOrGuideKeepsNoLargeResults)
{
    const char *const playlist = "#EXTM3U\n#EXTINF:-1,Channel one\nhttps://stream.invalid/1.ts\n"
                                 "#EXTINF:-1,Channel two\nhttps://stream.invalid/2.ts\n";
    ptv::Model::RefreshJob refresh(nullptr, 3);
    refresh.catalog = iptv::ParseExtendedM3u(playlist, 1);
    refresh.index.build(refresh.catalog);
    ASSERT_EQ(refresh.catalog.size(), 2u);
    refresh.release_results();
    EXPECT_TRUE(refresh.catalog.empty());
    EXPECT_EQ(refresh.index.size(), 0u);
    EXPECT_EQ(refresh.index.ranks.capacity(), 0u);

    const auto catalog = iptv::ParseExtendedM3u(playlist, 1);
    ptv::Model::GuideJob guide(nullptr);
    guide.channels = ptv::GuideChannels(catalog);
    const std::int64_t now = ptv::xmltv_time("20261008163000 +0000");
    {
        ptv::XmltvReader reader(guide.channels, now, guide.guide);
        ASSERT_TRUE(
            reader.feed("<tv><channel id=\"one\"><display-name>Channel one</display-name></channel>"
                        "<programme channel=\"one\" start=\"20261008160000 +0000\" "
                        "stop=\"20261008170000 +0000\"><title>News</title></programme></tv>"));
        ASSERT_TRUE(reader.finish());
    }
    ASSERT_EQ(guide.guide.count(), 1u);
    ASSERT_NE(guide.channels.size(), 0u);
    guide.release_results();
    EXPECT_EQ(guide.guide.count(), 0u);
    EXPECT_EQ(guide.channels.size(), 0u);
}

// A job with big results whose thread is slow to free it.
struct Lingering : ptv::jobs::Job
{
    Lingering() : Job(JobClass::discovery)
    {
    }
    ~Lingering() override
    {
        ptv::jobs::checkpoint("ptv-search", "destroy");
    }
    void run() override
    {
    }
};

// A job that has ended still counts until its thread has freed it: its memory is not back yet.
TEST_F(Jobs, AliveWithCountsAJobUntilItsThreadHasFreedIt)
{
    const auto destroy = host::hold({"ptv-search", "destroy"});
    unsigned start = 0;
    {
        auto job = std::make_shared<Lingering>();
        start = host::hold({"ptv-search", "start", job->id()});
        jobs.submit(job);
        jobs.poll();
        ASSERT_TRUE(soon([&] { return host::held(start); }));
        EXPECT_EQ(jobs.alive_with(&ptv::jobs::ClassInfo::big_results), 1u);
    } // its thread has the last of it
    host::release(start);
    ASSERT_TRUE(soon([&] { return host::held(destroy); })); // ended, and in ~Job
    EXPECT_EQ(jobs.alive_with(&ptv::jobs::ClassInfo::big_results), 1u);
    EXPECT_EQ(jobs.alive_with(&ptv::jobs::ClassInfo::decoder), 0u);
    host::release(destroy);
    EXPECT_TRUE(soon([&] { return jobs.alive_with(&ptv::jobs::ClassInfo::big_results) == 0; }));
    EXPECT_TRUE(soon([&] { return jobs.alive() == 0; }));
}

// A job that says on which thread it was freed.
struct Witnessed : ptv::jobs::Job
{
    explicit Witnessed(std::atomic<std::uintptr_t> *where)
        : Job(JobClass::address_check), where(where)
    {
    }
    ~Witnessed() override
    {
        where->store(this_thread());
    }
    void run() override
    {
    }
    std::atomic<std::uintptr_t> *where;
};

// The UI thread holds a copy of a job for a moment inside poll(). When the job's thread lets go
// of it meanwhile, that copy is the last, and ~Job runs on the free worker, not the UI thread.
TEST_F(Jobs, AJobTheUiThreadHeldLastIsFreedOnTheFreeWorker)
{
    static std::atomic<std::uintptr_t> where; // outlives a failed test's job
    where.store(0);
    unsigned end = 0;
    {
        auto job = std::make_shared<Witnessed>(&where);
        end = host::hold({"iptv-probe", "end", job->id()});
        jobs.submit(job);
        jobs.poll();
    } // its thread has the last of it
    ASSERT_TRUE(soon([&] { return host::held(end); }));
    bool asked = false, thread_let_go = false;
    policy.cancels = [&](const ptv::jobs::Job &)
    {
        if (asked)
            return false;
        asked = true;
        host::release(end);
        thread_let_go = soon([&] { return jobs.alive() == 0; }); // past its job.reset()
        return false;
    };
    jobs.poll();
    EXPECT_TRUE(asked);
    EXPECT_TRUE(thread_let_go);
    ASSERT_TRUE(soon([&] { return where.load() != 0; }));
    EXPECT_NE(where.load(), this_thread());
    EXPECT_TRUE(soon([&] { return !jobs.freeing() && jobs.alive() == 0; }));
}

// What the process does last: whatever is left of the network is counted here.
struct Witness
{
    ~Witness()
    {
        std::fprintf(stderr, "network users at exit=%u\n", host::network_users());
    }
};

// A job detached at the end of the process: shutdown() waits for its NetworkShutdown, which
// therefore runs before the static destructors.
// A poll() from inside an admission pass is a bug the host build stops at.
TEST(SchedulerDeathTest, APollInsideAnAdmissionPassAborts)
{
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_DEATH(
        {
            FakePolicy policy;
            ptv::jobs::Scheduler jobs(&policy);
            policy.admits = [&](const ptv::jobs::Job &, const ptv::jobs::View &)
            {
                jobs.poll();
                return Admit::wait;
            };
            jobs.submit(std::make_shared<Fake>());
            jobs.poll();
        },
        "poll\\(\\) inside an admission pass");
}

TEST(SchedulerDeathTest, ShutdownWaitsForEachNetworkShutdownBeforeTheProcessEnds)
{
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_EXIT(
        {
            static Witness witness;
            auto *jobs = new ptv::jobs::Scheduler(nullptr); // never destroyed: shutdown() alone
            auto job = std::make_shared<Fake>();
            job->body = [](Fake &)
            {
                (void)ptv::platform::network_init();
                ptv::platform::sleep_ms(50);
                ptv::platform::network_shutdown();
            };
            jobs->submit(job);
            jobs->poll();
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (host::network_users() == 0)
            {
                if (std::chrono::steady_clock::now() > until)
                    std::_Exit(2); // the job never came up: fail, never hang
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            jobs->shutdown();
            std::exit(0);
        },
        ::testing::ExitedWithCode(0), "network users at exit=0");
}

} // namespace
