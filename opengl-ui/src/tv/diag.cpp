// ProsperoTV - The diagnostic log: what the app did, written down while the viewer asks for it.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/diag.hpp"

#include <atomic>
#include <cstdarg>
#include <cstdio>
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

void set_log(Sink sink)
{
    g_log.store(sink, std::memory_order_release);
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
