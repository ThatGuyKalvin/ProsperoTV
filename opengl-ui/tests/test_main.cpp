// ProsperoTV - The PC tests' entry point.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/workers.hpp"
#include <gtest/gtest.h>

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
};
} // namespace

int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::AddGlobalTestEnvironment(new LogUiThreadWaits);
    return RUN_ALL_TESTS();
}
