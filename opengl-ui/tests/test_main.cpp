// ProsperoTV - The PC tests' entry point.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/workers.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <string>

namespace
{
// gtest runs every suite on this thread: one that does not opt in (ui_thread_check.hpp) still
// logs a wait on it.
class LogUiThreadWaits : public ::testing::Environment
{
  public:
    void SetUp() override
    {
        ptv::jobs::mark_ui_thread();
        ptv::jobs::set_mode(ptv::jobs::Mode::log);
    }
    // Over the whole run, only the source switch stalls and the pinned channel history are left
    // (UiThread.OnlyTheSourceSwitchStallsAreLeft).
    void TearDown() override
    {
        static const char *const left[] = {"load_cache", "Model::open reads", "refresh adopt reads",
                                           "observe_channels", "test: known"};
        for (const auto &site : ptv::jobs::known_stalls_seen())
            if (std::none_of(std::begin(left), std::end(left),
                             [&](const char *known) { return site == known; }))
                ADD_FAILURE() << "a KnownStall that should be gone: " << site;
    }
};
} // namespace

int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::AddGlobalTestEnvironment(new LogUiThreadWaits);
    return RUN_ALL_TESTS();
}
