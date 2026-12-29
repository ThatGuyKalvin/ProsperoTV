// ProsperoTV - The diagnostic log: off unless asked for, and what it says when on.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "host_platform.hpp"
#include "tv/diag.hpp"
#include "tv/platform.hpp"
#include "tv/settings.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace
{

std::vector<std::string> g_lines;
unsigned g_write_ms = 0; // how long a kept line takes, on the stand-in clock
std::uint64_t g_fake_us = 0;

void keep(const char *line)
{
    g_lines.emplace_back(line);
}

void keep_slowly(const char *line)
{
    keep(line);
    host::set_monotonic_us(ptv::platform::monotonic_us() + g_write_ms * 1000ull);
}

class DiagTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        g_lines.clear();
        ptv::diag::set_sink(keep);
        ptv::diag::set_enabled(false);
        ptv::diag::set_forced(false);
    }
    void TearDown() override
    {
        ptv::diag::set_enabled(false);
        ptv::diag::set_forced(false);
        ptv::diag::set_sink(nullptr);
    }
};

TEST_F(DiagTest, NothingIsWrittenUntilItIsTurnedOn)
{
    EXPECT_FALSE(ptv::diag::enabled());
    ptv::diag::event("tab %s", "Live TV");
    tv_diag_line("decoder call");
    EXPECT_TRUE(g_lines.empty());
    EXPECT_EQ(tv_diag_enabled(), 0);

    ptv::diag::set_enabled(true);
    EXPECT_EQ(tv_diag_enabled(), 1);
    ptv::diag::event("tab %s", "Live TV");
    tv_diag_line("decoder call 100% done"); // a line from C is text, not a format
    ASSERT_EQ(g_lines.size(), 2u);
    EXPECT_EQ(g_lines[0], "tab Live TV");
    EXPECT_EQ(g_lines[1], "decoder call 100% done");

    ptv::diag::set_enabled(false);
    ptv::diag::event("after");
    EXPECT_EQ(g_lines.size(), 2u);
}

TEST_F(DiagTest, ABuildCanKeepItOnWhateverTheSettingSays)
{
    ptv::diag::set_forced(true);
    ptv::diag::set_enabled(false);
    EXPECT_TRUE(ptv::diag::enabled());
    ptv::diag::event("kept");
    EXPECT_EQ(g_lines.size(), 1u);
}

TEST_F(DiagTest, ReportsTheActualSinkDestinationWithoutBorrowingItsStorage)
{
    std::string path = "/data/prosperotv/profiles/test/logs/debug-trace.txt";
    ptv::diag::set_sink(keep, path);
    const auto expected = path;
    path.clear();
    EXPECT_EQ(ptv::diag::destination(), expected);
    ptv::diag::set_sink(nullptr);
    EXPECT_EQ(ptv::diag::destination(), "debug-trace.txt");
}

TEST_F(DiagTest, ALongLineIsCutNotSplit)
{
    ptv::diag::set_enabled(true);
    ptv::diag::event("%s", std::string(2000, 'x').c_str());
    ASSERT_EQ(g_lines.size(), 1u);
    EXPECT_EQ(g_lines[0].size(), 511u);
}

TEST_F(DiagTest, TheSettingIsOffByDefaultAndRemembered)
{
    char pattern[] = "/tmp/prosperotv-diag-XXXXXX";
    const std::string dir = mkdtemp(pattern);
    EXPECT_FALSE(ptv::Settings{}.diagnostics);
    EXPECT_FALSE(ptv::load_settings(dir).diagnostics); // no file yet
    ptv::Settings settings;
    settings.volume = 40;
    ASSERT_TRUE(ptv::save_settings(dir, settings));
    EXPECT_FALSE(ptv::load_settings(dir).diagnostics);
    settings.diagnostics = true;
    ASSERT_TRUE(ptv::save_settings(dir, settings));
    EXPECT_TRUE(ptv::load_settings(dir).diagnostics);
    EXPECT_EQ(ptv::load_settings(dir).volume, 40);
    EXPECT_FALSE(ptv::load_settings(dir).stats_line);
    settings.stats_line = true;
    ASSERT_TRUE(ptv::save_settings(dir, settings));
    EXPECT_TRUE(ptv::load_settings(dir).stats_line);
    // A file written before the switch existed leaves it off.
    std::ofstream(dir + "/prosperotv-interface-v1.txt") << "reduced_motion=1\nsounds=1\n";
    EXPECT_FALSE(ptv::load_settings(dir).diagnostics);
    EXPECT_TRUE(ptv::load_settings(dir).reduced_motion);
    std::filesystem::remove_all(dir);
}

// The frame timer, on the stand-in clock: a frame is the times its phases take.
class FrameTimer : public ::testing::Test
{
  protected:
    using Phase = ptv::diag::FramePhase;

    void SetUp() override
    {
        host::reset();
        host::set_monotonic_us(5'000'000);
        g_lines.clear();
        g_write_ms = 0;
        ptv::diag::set_log(keep_slowly);
    }
    void TearDown() override
    {
        ptv::diag::set_log(nullptr);
        host::reset();
    }
    static void pass(unsigned ms)
    {
        host::set_monotonic_us(ptv::platform::monotonic_us() + ms * 1000ull);
    }
    // input, update (with poll inside it), other, draw and swap, as the menu loop runs them.
    void frame(ptv::diag::FrameTimer &timer, std::uint64_t number, unsigned input, unsigned update,
               unsigned poll, unsigned draw, unsigned swap)
    {
        timer.begin();
        pass(input);
        timer.mark(Phase::input);
        {
            const ptv::diag::FramePart part(Phase::poll);
            pass(poll);
        }
        pass(update - poll);
        timer.mark(Phase::update);
        timer.mark(Phase::other);
        pass(draw);
        timer.mark(Phase::draw);
        pass(swap);
        timer.mark(Phase::swap);
        timer.end(number);
    }
    // count frames of 16 ms, numbered from number on.
    void fast(ptv::diag::FrameTimer &timer, std::uint64_t number, unsigned count)
    {
        for (unsigned i = 0; i < count; ++i)
            frame(timer, number + i, 1, 3, 1, 3, 9);
    }
    static std::size_t heap()
    {
        return 300u << 20;
    }
};

TEST_F(FrameTimer, ASlowFrameIsLoggedWithEachPhase)
{
    ptv::diag::FrameTimer timer(ptv::platform::monotonic_us, heap);
    frame(timer, 7, 1, 962, 950, 5, 2);
    ASSERT_EQ(g_lines.size(), 1u);
    EXPECT_EQ(g_lines[0], "[slow] frame=7 970 ms input=1 update=962 poll=950 draw=5 swap=2 "
                          "other=0 heap=300 MB");

    // Under the budget, but one phase of work took longer than a refresh.
    fast(timer, 8, 70);
    frame(timer, 78, 0, 20, 0, 2, 11);
    ASSERT_EQ(g_lines.size(), 2u);
    EXPECT_EQ(g_lines[1], "[slow] frame=78 33 ms input=0 update=20 poll=0 draw=2 swap=11 "
                          "other=0 heap=300 MB");

    // What happens after the last mark is other: a setting saved, the storage checks.
    fast(timer, 79, 70);
    timer.begin();
    pass(3);
    timer.mark(Phase::input);
    pass(45);
    timer.end(149);
    ASSERT_EQ(g_lines.size(), 3u);
    EXPECT_EQ(g_lines[2], "[slow] frame=149 48 ms input=3 update=0 poll=0 draw=0 swap=0 "
                          "other=45 heap=300 MB");
}

TEST_F(FrameTimer, SlowFramesAreRateLimitedAndCounted)
{
    ptv::diag::FrameTimer timer(ptv::platform::monotonic_us);
    frame(timer, 1, 0, 100, 0, 1, 1);
    frame(timer, 2, 0, 170, 0, 1, 1);
    frame(timer, 3, 0, 60, 0, 1, 1);
    frame(timer, 4, 0, 5, 0, 1, 10); // fast: not counted
    ASSERT_EQ(g_lines.size(), 1u);
    EXPECT_EQ(g_lines[0].rfind("[slow] frame=1 102 ms", 0), 0u) << g_lines[0];
    fast(timer, 5, 46); // the next frame ends just past a second after the line
    ASSERT_EQ(g_lines.size(), 1u);
    frame(timer, 70, 0, 50, 0, 1, 1);
    ASSERT_EQ(g_lines.size(), 2u);
    EXPECT_EQ(g_lines[1], "[slow] frame=70 52 ms input=0 update=50 poll=0 draw=1 swap=1 "
                          "other=0 (+2 not shown, worst 172 ms)");
    fast(timer, 71, 70);
    frame(timer, 141, 0, 50, 0, 1, 1);
    ASSERT_EQ(g_lines.size(), 3u);
    EXPECT_EQ(g_lines[2].find("not shown"), std::string::npos) << g_lines[2];
}

TEST_F(FrameTimer, LeftOutFramesAreSummedUpOnceTheGapHasPassed)
{
    ptv::diag::FrameTimer timer(ptv::platform::monotonic_us);
    frame(timer, 1, 0, 100, 0, 1, 1);
    frame(timer, 2, 0, 170, 0, 1, 1);
    frame(timer, 3, 0, 60, 0, 1, 1);
    fast(timer, 4, 30); // under a second since the line
    ASSERT_EQ(g_lines.size(), 1u);
    fast(timer, 34, 20);
    ASSERT_EQ(g_lines.size(), 2u);
    EXPECT_EQ(g_lines[1], "[slow] +2 not shown, worst 172 ms, last at frame 3");
    fast(timer, 74, 200);
    EXPECT_EQ(g_lines.size(), 2u);
}

TEST_F(FrameTimer, AStallIsAlwaysWritten)
{
    ptv::diag::FrameTimer timer(ptv::platform::monotonic_us);
    frame(timer, 1, 0, 100, 0, 1, 1);
    frame(timer, 2, 0, 248, 0, 1, 0); // 249 ms: left out
    frame(timer, 3, 0, 300, 290, 1, 1);
    frame(timer, 4, 0, 962, 0, 5, 2);
    ASSERT_EQ(g_lines.size(), 3u);
    EXPECT_EQ(g_lines[1], "[slow] frame=3 302 ms input=0 update=300 poll=290 draw=1 swap=1 "
                          "other=0 (+1 not shown, worst 249 ms)");
    EXPECT_EQ(g_lines[2], "[slow] frame=4 969 ms input=0 update=962 poll=0 draw=5 swap=2 "
                          "other=0");
}

TEST_F(FrameTimer, TheTimeToWriteALineIsShownButNeverSlowByItself)
{
    // The line is written after end(): what that took is the next frame's.
    g_write_ms = 30;
    ptv::diag::FrameTimer timer(ptv::platform::monotonic_us);
    frame(timer, 1, 0, 300, 0, 1, 1);
    frame(timer, 2, 0, 2, 0, 1, 13); // 46 ms with the write
    fast(timer, 3, 70);
    EXPECT_EQ(g_lines.size(), 1u);
    g_write_ms = 0;
    frame(timer, 73, 0, 50, 0, 1, 1);
    ASSERT_EQ(g_lines.size(), 2u);
    EXPECT_EQ(g_lines[1], "[slow] frame=73 52 ms input=0 update=50 poll=0 draw=1 swap=1 "
                          "other=0 write=30");
    // A slow frame right after a line has the write in other.
    g_write_ms = 30;
    fast(timer, 74, 70);
    frame(timer, 144, 0, 300, 0, 1, 1);
    frame(timer, 145, 0, 300, 0, 1, 1);
    ASSERT_EQ(g_lines.size(), 4u);
    EXPECT_EQ(g_lines[3], "[slow] frame=145 332 ms input=0 update=300 poll=0 draw=1 swap=1 "
                          "other=30 write=30");
}

TEST_F(FrameTimer, FastFramesSayNothing)
{
    ptv::diag::FrameTimer timer(ptv::platform::monotonic_us, heap);
    for (std::uint64_t number = 1; number <= 600; ++number)
        frame(timer, number, 1, 3, 2, 4, 9);
    // One missed refresh with the time in swap, waiting for the display: left to the statistics.
    frame(timer, 601, 1, 12, 10, 4, 16);
    frame(timer, 602, 0, 1, 0, 1, 32);
    // A picture saved for a script is left out, and only that.
    timer.begin();
    pass(2);
    timer.mark(Phase::draw);
    pass(200);
    timer.skip();
    pass(10);
    timer.mark(Phase::swap);
    timer.end(603);
    // A frame discarded, and the time after it.
    timer.begin();
    pass(200);
    timer.discard();
    timer.end(604);
    pass(500);
    frame(timer, 605, 1, 3, 2, 4, 9);
    // A clock that reads 0 times nothing.
    ptv::diag::FrameTimer unset([] { return g_fake_us; });
    unset.begin();
    g_fake_us = 300'000;
    unset.end(1);
    EXPECT_TRUE(g_lines.empty()) << g_lines.front();
}

TEST_F(FrameTimer, APartOutsideATimedFrameIsNotCounted)
{
    {
        const ptv::diag::FramePart part(Phase::poll); // no timer at all
        pass(100);
    }
    ptv::diag::FrameTimer timer(ptv::platform::monotonic_us);
    timer.begin();
    timer.end(1);
    timer.discard();
    {
        const ptv::diag::FramePart part(Phase::poll); // between frames
        pass(100);
    }
    frame(timer, 2, 0, 50, 45, 1, 1);
    ASSERT_EQ(g_lines.size(), 1u);
    EXPECT_EQ(g_lines[0], "[slow] frame=2 52 ms input=0 update=50 poll=45 draw=1 swap=1 other=0");

    // Discarded while a part is open: the part adds nothing.
    timer.discard();
    fast(timer, 3, 70);
    timer.begin();
    {
        const ptv::diag::FramePart part(Phase::poll);
        pass(100);
        timer.discard();
    }
    timer.end(73);
    timer.begin();
    timer.end(74);
    EXPECT_EQ(g_lines.size(), 1u);
}

TEST_F(FrameTimer, AClockThatGoesBackGivesNothing)
{
    ptv::diag::FrameTimer timer(ptv::platform::monotonic_us);
    timer.begin();
    pass(5);
    timer.mark(Phase::input);
    host::set_monotonic_us(ptv::platform::monotonic_us() - 3000); // back
    timer.mark(Phase::update);
    pass(50); // 47 ms past the last mark
    timer.mark(Phase::draw);
    timer.end(1);
    ASSERT_EQ(g_lines.size(), 1u);
    EXPECT_EQ(g_lines[0], "[slow] frame=1 52 ms input=5 update=0 poll=0 draw=47 swap=0 other=0");
}

} // namespace
