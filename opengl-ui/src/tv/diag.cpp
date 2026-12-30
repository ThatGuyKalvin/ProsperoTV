// ProsperoTV - The diagnostic log: what the app did, written down while the viewer asks for it.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/diag.hpp"

#ifndef TV_ASSERT_UI_THREAD
#define TV_ASSERT_UI_THREAD 0 // abort when the frame timer is used off its thread
#endif
#if TV_ASSERT_UI_THREAD
#include "tv/platform.hpp"
#endif

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <mutex>

namespace ptv::diag
{

namespace
{

std::atomic<bool> g_enabled{false};
std::atomic<bool> g_forced{false};
std::atomic<Sink> g_sink{nullptr};
std::atomic<Sink> g_log{nullptr};
std::mutex g_destination_mutex;
std::string g_destination = "debug-trace.txt";
std::atomic<FrameTimer *> g_frame{nullptr};

unsigned ms(std::uint64_t us)
{
    return static_cast<unsigned>((us + 500) / 1000);
}

} // namespace

void set_sink(Sink sink, std::string_view destination)
{
    {
        const std::lock_guard lock(g_destination_mutex);
        g_destination = destination.empty() ? "debug-trace.txt" : destination;
    }
    g_sink.store(sink, std::memory_order_release);
}

std::string destination()
{
    const std::lock_guard lock(g_destination_mutex);
    return g_destination;
}

void set_enabled(bool on)
{
    g_enabled.store(on, std::memory_order_release);
}

void set_forced(bool forced)
{
    g_forced.store(forced, std::memory_order_release);
}

bool enabled()
{
    return g_enabled.load(std::memory_order_acquire) || g_forced.load(std::memory_order_acquire);
}

void event(const char *format, ...)
{
    if (!enabled())
        return;
    const Sink sink = g_sink.load(std::memory_order_acquire);
    if (sink == nullptr)
        return;
    char line[512];
    va_list arguments;
    va_start(arguments, format);
    const int length = std::vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    if (length > 0)
        sink(line);
}

Sink set_log(Sink sink)
{
    return g_log.exchange(sink, std::memory_order_acq_rel);
}
void log(const char *format, ...)
{
    char line[256];
    va_list arguments;
    va_start(arguments, format);
    const int length = std::vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    if (length <= 0)
        return;
    if (const Sink sink = g_log.load(std::memory_order_acquire))
        sink(line);
    event("%s", line);
}

Section::Section(const char *name) : name_(name), started_(std::chrono::steady_clock::now())
{
}
Section::~Section()
{
    tv_diag_slow(name_, elapsed_ms());
}
unsigned Section::elapsed_ms() const
{
    return static_cast<unsigned>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - started_)
                                     .count());
}

FrameTimer::FrameTimer(Clock now_us, Heap heap_bytes, unsigned budget_ms, unsigned min_gap_ms)
    : now_(now_us), heap_(heap_bytes), budget_us_(std::uint64_t{budget_ms} * 1000),
      gap_us_(std::uint64_t{min_gap_ms} * 1000)
{
}

FrameTimer::~FrameTimer()
{
    FrameTimer *self = this;
    g_frame.compare_exchange_strong(self, nullptr);
}

void FrameTimer::check_thread()
{
#if TV_ASSERT_UI_THREAD
    if (!owned_)
    {
        owner_ = platform::current_thread();
        owned_ = true;
    }
    else if (!platform::same_thread(owner_, platform::current_thread()))
    {
        std::fprintf(stderr, "FrameTimer used off the thread that times its frames\n");
        std::abort();
    }
#else
    (void)owner_;
    (void)owned_;
#endif
}

void FrameTimer::begin()
{
    check_thread();
    const std::uint64_t now = now_();
    const std::uint64_t ended = ended_at_;
    const bool after_line = after_line_;
    ended_at_ = 0;
    after_line_ = false;
    running_ = now != 0;
    if (!running_)
        return;
    g_frame.store(this, std::memory_order_relaxed);
    for (std::uint64_t &phase : phases_)
        phase = 0;
    started_ = marked_ = now;
    excused_us_ = 0;
    if (ended != 0 && now > ended)
    {
        // Start to start: what came after the last end() belongs to this frame.
        started_ = ended;
        phases_[static_cast<unsigned>(FramePhase::other)] = now - ended;
        if (after_line)
            excused_us_ = write_us_ = now - ended;
    }
}

void FrameTimer::mark(FramePhase phase)
{
    check_thread();
    if (!running_)
        return;
    const std::uint64_t now = now_();
    if (now <= marked_)
        return; // a clock that went back gives nothing, and takes nothing back
    phases_[static_cast<unsigned>(phase)] += now - marked_;
    marked_ = now;
}

void FrameTimer::skip()
{
    check_thread();
    if (!running_)
        return;
    const std::uint64_t now = now_();
    if (now <= marked_)
        return;
    started_ += now - marked_;
    marked_ = now;
}

void FrameTimer::discard()
{
    check_thread();
    running_ = false;
    ended_at_ = 0;
    after_line_ = false;
}

void FrameTimer::clear_hidden()
{
    hidden_ = 0;
    hidden_worst_us_ = 0;
    hidden_last_ = 0;
}

void FrameTimer::end(std::uint64_t frame)
{
    check_thread();
    if (!running_)
        return;
    mark(FramePhase::other);
    running_ = false;
    ended_at_ = marked_;
    const std::uint64_t total = marked_ - started_;
    // The previous line's writing is shown, but is not why this frame is slow.
    const std::uint64_t judged = total - excused_us_;
    std::uint64_t work = phases_[static_cast<unsigned>(FramePhase::other)] - excused_us_;
    for (const FramePhase phase : {FramePhase::input, FramePhase::update, FramePhase::draw})
        work = std::max(work, phases_[static_cast<unsigned>(phase)]);
    const bool slow = judged >= budget_us_ || work > kRefreshUs;
    const bool waited = !written_ || marked_ - written_at_ >= gap_us_;
    if (slow && !waited && judged < kAlwaysUs)
    {
        ++hidden_;
        hidden_worst_us_ = std::max(hidden_worst_us_, total);
        hidden_last_ = frame;
        return;
    }
    if (!slow && (hidden_ == 0 || !waited))
        return;
    if (slow)
        write(frame, total);
    else
    {
        char wrote[32] = "";
        if (write_us_ >= 1000)
            std::snprintf(wrote, sizeof(wrote), " write=%u", ms(write_us_));
        log("[slow] +%u not shown, worst %u ms, last at frame %llu%s", hidden_,
            ms(hidden_worst_us_), static_cast<unsigned long long>(hidden_last_), wrote);
    }
    write_us_ = 0;
    clear_hidden();
    written_ = after_line_ = true;
    written_at_ = marked_;
}

void FrameTimer::write(std::uint64_t frame, std::uint64_t total_us)
{
    const auto phase = [this](FramePhase which)
    { return ms(phases_[static_cast<unsigned>(which)]); };
    char heap[32] = "";
    if (heap_ != nullptr)
        std::snprintf(heap, sizeof(heap), " heap=%zu MB", heap_() >> 20);
    char wrote[32] = "";
    if (write_us_ >= 1000)
        std::snprintf(wrote, sizeof(wrote), " write=%u", ms(write_us_));
    char hidden[64] = "";
    if (hidden_ != 0)
        std::snprintf(hidden, sizeof(hidden), " (+%u not shown, worst %u ms)", hidden_,
                      ms(hidden_worst_us_));
    log("[slow] frame=%llu %u ms input=%u update=%u poll=%u draw=%u swap=%u other=%u%s%s%s",
        static_cast<unsigned long long>(frame), ms(total_us), phase(FramePhase::input),
        phase(FramePhase::update), phase(FramePhase::poll), phase(FramePhase::draw),
        phase(FramePhase::swap), phase(FramePhase::other), heap, wrote, hidden);
}

FramePart::FramePart(FramePhase phase)
    : timer_(g_frame.load(std::memory_order_relaxed)), phase_(phase)
{
    if (timer_ != nullptr && timer_->running_)
    {
        timer_->check_thread();
        started_ = timer_->now_();
    }
    else
        timer_ = nullptr;
}

FramePart::~FramePart()
{
    if (timer_ == nullptr || !timer_->running_)
        return;
    timer_->check_thread();
    const std::uint64_t now = timer_->now_();
    if (now > started_)
        timer_->phases_[static_cast<unsigned>(phase_)] += now - started_;
}

} // namespace ptv::diag

extern "C" int tv_diag_enabled(void)
{
    return ptv::diag::enabled() ? 1 : 0;
}

extern "C" void tv_diag_line(const char *line)
{
    if (line != nullptr)
        ptv::diag::event("%s", line);
}

extern "C" void tv_diag_slow(const char *what, unsigned ms)
{
    if (ms >= 250u)
        ptv::diag::log("[stall] %s: %u ms", what, ms);
}
