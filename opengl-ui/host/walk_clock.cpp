// ProsperoTV - Simulated time for the scripted walk: the same pictures every run.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "walk_clock.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <pthread.h>

namespace host
{

struct WalkClock::Worker
{
    WalkClock *clock = nullptr;
    void *(*entry)(void *) = nullptr;
    void *argument = nullptr;
    pthread_t thread{};
    bool awake = false;
    bool ended = false;
    std::shared_ptr<Worker> self; // held until the thread has ended
};

thread_local WalkClock::Worker *WalkClock::current_ = nullptr;

namespace
{

// A worker that never sleeps nor ends would hang the walk: say so instead.
constexpr std::chrono::seconds kStuck{120};

[[noreturn]] void stuck(const char *what)
{
    std::fprintf(stderr, "simulated clock: %s\n", what);
    std::abort();
}

} // namespace

void WalkClock::settle(std::unique_lock<std::mutex> &lock)
{
    if (!changed_.wait_for(lock, kStuck, [this] { return running_ == 0; }))
        stuck("a worker neither slept nor ended for two minutes");
}

void WalkClock::park(std::unique_lock<std::mutex> &lock, Worker &worker, std::uint64_t due)
{
    worker.awake = false;
    sleepers_.push_back({due, order_++, &worker});
    --running_;
    changed_.notify_all();
    changed_.wait(lock, [&worker] { return worker.awake; });
}

bool WalkClock::wake_next(std::unique_lock<std::mutex> &lock, std::uint64_t limit)
{
    settle(lock);
    const auto next =
        std::min_element(sleepers_.begin(), sleepers_.end(), [](const Sleeper &a, const Sleeper &b)
                         { return a.due != b.due ? a.due < b.due : a.order < b.order; });
    if (next == sleepers_.end() || next->due > limit)
        return false;
    now_us_ = std::max(now_us_, next->due);
    next->worker->awake = true;
    sleepers_.erase(next);
    ++running_;
    changed_.notify_all();
    settle(lock);
    return true;
}

void WalkClock::advance_us(std::uint64_t microseconds)
{
    std::unique_lock<std::mutex> lock(mutex_);
    const std::uint64_t target = now_us_ + microseconds;
    while (wake_next(lock, target))
    {
    }
    now_us_ = std::max(now_us_, target);
}

void *WalkClock::run(void *argument)
{
    const std::shared_ptr<Worker> worker = static_cast<Worker *>(argument)->self;
    WalkClock &clock = *worker->clock;
    current_ = worker.get();
    {
        std::unique_lock<std::mutex> lock(clock.mutex_);
        clock.changed_.wait(lock, [&worker] { return worker->awake; });
    }
    void *result = worker->entry(worker->argument);
    const std::lock_guard<std::mutex> lock(clock.mutex_);
    worker->ended = true;
    worker->self.reset();
    --clock.running_;
    clock.changed_.notify_all();
    return result;
}

void *WalkClock::thread_start(void *(*entry)(void *), void *argument, std::size_t stack_bytes)
{
    pthread_attr_t attributes;
    if (pthread_attr_init(&attributes) != 0)
        return nullptr;
    pthread_attr_setstacksize(&attributes, stack_bytes);
    auto worker = std::make_shared<Worker>();
    worker->clock = this;
    worker->entry = entry;
    worker->argument = argument;
    worker->self = worker;
    const std::lock_guard<std::mutex> lock(mutex_);
    const int result = pthread_create(&worker->thread, &attributes, &WalkClock::run, worker.get());
    pthread_attr_destroy(&attributes);
    if (result != 0)
    {
        worker->self.reset();
        return nullptr;
    }
    // Due now: it runs once the frame loop next lets time pass.
    sleepers_.push_back({now_us_, order_++, worker.get()});
    return new std::shared_ptr<Worker>(std::move(worker));
}

int WalkClock::thread_join(void *thread)
{
    auto *handle = static_cast<std::shared_ptr<Worker> *>(thread);
    if (current_ != nullptr)
    {
        // A worker waits for another one by sleeping, so that one gets its turn.
        const auto ended = [&]
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            return (*handle)->ended;
        };
        while (!ended())
            sleep_ms(1);
    }
    else
    {
        std::unique_lock<std::mutex> lock(mutex_);
        settle(lock);
        while (!(*handle)->ended)
            if (!wake_next(lock, std::numeric_limits<std::uint64_t>::max()))
                stuck("joined a thread that nothing will wake");
    }
    const int result = pthread_join((*handle)->thread, nullptr);
    if (result == 0)
        delete handle;
    return result;
}

int WalkClock::thread_detach(void *thread)
{
    auto *handle = static_cast<std::shared_ptr<Worker> *>(thread);
    const int result = pthread_detach((*handle)->thread);
    delete handle;
    return result;
}

void WalkClock::sleep_ms(unsigned milliseconds)
{
    const std::uint64_t duration = std::uint64_t(milliseconds) * 1000u;
    if (current_ == nullptr)
    {
        advance_us(duration);
        return;
    }
    std::unique_lock<std::mutex> lock(mutex_);
    park(lock, *current_, now_us_ + duration);
}

std::uint64_t WalkClock::monotonic_us()
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return now_us_;
}

std::uint64_t WalkClock::unix_time()
{
    return unix_start_ + monotonic_us() / 1000000u;
}

} // namespace host
