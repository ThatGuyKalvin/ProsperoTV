// ProsperoTV - Test fixtures whose UI thread must never wait.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tv/workers.hpp"
#include <gtest/gtest.h>

// The test's thread is the UI thread, and each wait on it outside AllowBlocking or KnownStall
// is kept. The destructor runs after the derived fixture's members are gone, and gtest counts a
// failure added there for the test. Other suites run with Mode::log (test_main.cpp).
class UiThreadChecked : public ::testing::Test
{
  protected:
    UiThreadChecked()
    {
        ptv::jobs::mark_ui_thread();
        (void)ptv::jobs::take_violations();
        ptv::jobs::set_mode(ptv::jobs::Mode::record);
    }
    ~UiThreadChecked() override
    {
        report();
    }

  private:
    static void report()
    {
        for (const auto &violation : ptv::jobs::take_violations())
            ADD_FAILURE() << "the UI thread waited: " << ptv::jobs::name(violation.what)
                          << " at " << violation.site << "\n"
                          << violation.callers;
        ptv::jobs::set_mode(ptv::jobs::Mode::log);
    }
};
