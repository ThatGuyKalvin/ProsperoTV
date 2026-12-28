// ProsperoTV - Simulated time for the scripted walk: the same pictures every run.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "host_platform.hpp"

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace host
{

// Time moves only when the frame loop says so, and one thread runs at a time.
// A worker started by the interface (a download, an image, a search) first runs
// at the next advance(); it then runs until it sleeps or ends, while everything
// else waits. How long its work takes on this machine is therefore never
// seen: only the delays of the stand-in network are, in simulated time.
class WalkClock final : public Clock
{
  public:
    explicit WalkClock(std::uint64_t unix_seconds) : unix_start_(unix_seconds)
    {
    }

    // From the frame loop: every worker due by then has run when this returns.
    void advance_us(std::uint64_t microseconds);

    void *thread_start(void *(*entry)(void *), void *argument, std::size_t stack_bytes) override;
    int thread_join(void *thread) override;
    int thread_detach(void *thread) override;
    void sleep_ms(unsigned milliseconds) override;
    std::uint64_t unix_time() override;
    std::uint64_t monotonic_us() override;

  private:
    struct Worker;
    struct Sleeper
    {
        std::uint64_t due;
        std::uint64_t order; // the first to fall asleep wakes first
        Worker *worker;
    };

    static void *run(void *argument);
    void park(std::unique_lock<std::mutex> &lock, Worker &worker, std::uint64_t due);
    void settle(std::unique_lock<std::mutex> &lock);
    // Lets the next sleeper due by `limit` run, and waits for it. False: there is none.
    bool wake_next(std::unique_lock<std::mutex> &lock, std::uint64_t limit);

    std::mutex mutex_;
    std::condition_variable changed_;
    std::vector<Sleeper> sleepers_;
    std::uint64_t now_us_ = 1000000; // zero means "not set" to some callers
    std::uint64_t unix_start_ = 0;
    std::uint64_t order_ = 0;
    int running_ = 0;

    static thread_local Worker *current_;
};

} // namespace host
