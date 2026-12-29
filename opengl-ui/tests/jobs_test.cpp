// ProsperoTV - The UI thread never waits, and tests hold jobs where they choose.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "host_platform.hpp"
#include "tv/diag.hpp"
#include "tv/platform.hpp"
#include "tv/workers.hpp"
#include "ui_thread_check.hpp"
#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <chrono>
#include <functional>
#include <string>
#include <thread>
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

} // namespace
