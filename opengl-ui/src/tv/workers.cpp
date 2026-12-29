// ProsperoTV - What the background workers share: turns at the cache files, and freeing.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/workers.hpp"
#include "tv/diag.hpp"
#include "tv/platform.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <utility>
#if defined(__linux__)
#include <cxxabi.h>
#include <execinfo.h>
#endif

namespace ptv::jobs
{
namespace
{
std::atomic<Mode> g_mode{Mode::off};
std::atomic<bool> g_marked{false};
std::atomic<std::uintptr_t> g_ui{0};
// AllowBlocking and KnownStall scopes open on the UI thread; only that thread changes them.
std::atomic<unsigned> g_allowed{0}, g_known_open{0};
std::atomic<void (*)()> g_flush{nullptr};
std::atomic<CheckpointHook> g_hook{nullptr};
std::mutex g_seen_mutex;
std::vector<Violation> g_violations;
std::vector<std::string> g_known;
// How often each wait and known site was met: a line the first time, then at 10, 100, ...
struct Seen
{
    Block what;
    const char *site;
    bool known;
    std::uint64_t count;
};
std::vector<Seen> g_seen;

// Under g_seen_mutex. The count when it is time for a line, else 0.
std::uint64_t count_seen(Block what, const char *site, bool known)
{
    auto found = std::find_if(g_seen.begin(), g_seen.end(), [&](const Seen &seen)
                              { return seen.known == known && seen.what == what &&
                                       std::string_view(seen.site) == site; });
    if (found == g_seen.end())
    {
        g_seen.push_back({what, site, known, 0});
        found = g_seen.end() - 1;
    }
    const std::uint64_t count = ++found->count;
    std::uint64_t mark = 1;
    while (mark < count)
        mark *= 10;
    return mark == count ? count : 0;
}

// The frames above report() and blocking(): the wait and who asked for it.
[[gnu::noinline]] std::string callers()
{
#if defined(__linux__)
    void *frames[6];
    const int depth = backtrace(frames, 6);
    char **symbols = backtrace_symbols(frames, depth);
    if (symbols == nullptr)
        return {};
    std::string text;
    for (int i = 3; i < depth; ++i)
    {
        std::string line = symbols[i];
        // binary(mangled+0x1f) [0x...]: the name, readable when it can be
        const auto open = line.find('('), plus = line.find('+', open);
        if (open != std::string::npos && plus != std::string::npos && plus > open + 1)
        {
            int status = 0;
            char *readable = abi::__cxa_demangle(line.substr(open + 1, plus - open - 1).c_str(),
                                                 nullptr, nullptr, &status);
            if (status == 0 && readable != nullptr)
                line = readable;
            std::free(readable);
        }
        text += "  " + line + "\n";
    }
    std::free(symbols);
    return text;
#else
    return {};
#endif
}

[[gnu::noinline]] void report(Mode mode, Block what, const char *site)
{
    if (mode == Mode::abort)
    {
        diag::log("[stall] ABORT what=%s site=%s", name(what), site);
        std::fprintf(stderr, "[stall] ABORT what=%s site=%s\n", name(what), site);
        if (const auto flush = g_flush.load())
            flush();
        std::abort();
    }
    const std::lock_guard lock(g_seen_mutex);
    if (const auto count = count_seen(what, site, false))
        diag::log("[stall] what=%s site=%s count=%llu", name(what), site,
                  static_cast<unsigned long long>(count));
    if (mode == Mode::record)
        g_violations.push_back({what, site, callers()});
}

std::int64_t steady_us()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// The UI thread, with checks on: what a scope opened there counts for.
bool checked()
{
    return g_mode.load(std::memory_order_relaxed) != Mode::off && on_ui_thread();
}
} // namespace

void set_mode(Mode mode)
{
    g_mode.store(mode, std::memory_order_relaxed);
}
Mode mode()
{
    return g_mode.load(std::memory_order_relaxed);
}
void mark_ui_thread()
{
    g_ui.store(platform::current_thread(), std::memory_order_relaxed);
    g_marked.store(true, std::memory_order_release);
}
bool on_ui_thread()
{
    return g_marked.load(std::memory_order_acquire) &&
           platform::same_thread(g_ui.load(std::memory_order_relaxed), platform::current_thread());
}
void blocking(Block what, const char *site)
{
    const Mode mode = g_mode.load(std::memory_order_relaxed);
    if (mode == Mode::off || !on_ui_thread() || g_allowed.load(std::memory_order_relaxed) != 0 ||
        g_known_open.load(std::memory_order_relaxed) != 0)
        return;
    report(mode, what, site);
}
void set_before_abort(void (*flush)())
{
    g_flush.store(flush);
}
const char *name(Block what)
{
    switch (what)
    {
    case Block::join:
        return "join";
    case Block::sleep:
        return "sleep";
    case Block::wait_turn:
        return "wait_turn";
    case Block::wait_free:
        return "wait_free";
    case Block::disk_bulk:
        return "disk_bulk";
    }
    return "?";
}

AllowBlocking::AllowBlocking(const char *why) : counted_(checked())
{
    (void)why;
    if (counted_)
        g_allowed.fetch_add(1, std::memory_order_relaxed);
}
AllowBlocking::~AllowBlocking()
{
    if (counted_)
        g_allowed.fetch_sub(1, std::memory_order_relaxed);
}

KnownStall::KnownStall(const char *site) : counted_(checked())
{
    if (!counted_)
        return;
    g_known_open.fetch_add(1, std::memory_order_relaxed);
    if (g_allowed.load(std::memory_order_relaxed) != 0)
        return; // teardown: allowed, not a stall
    const std::lock_guard lock(g_seen_mutex);
    if (const auto count = count_seen(Block::join, site, true))
        diag::log("[stall] known site=%s count=%llu", site, static_cast<unsigned long long>(count));
    if (std::find(g_known.begin(), g_known.end(), site) != g_known.end())
        return;
    g_known.emplace_back(site);
    std::fprintf(stderr, "[stall] known site=%s first\n", site); // once each, for a run's log
}
KnownStall::~KnownStall()
{
    if (counted_)
        g_known_open.fetch_sub(1, std::memory_order_relaxed);
}

DiskScope::DiskScope(Disk kind, const char *site) : site_(site), started_us_(steady_us())
{
    if (kind == Disk::bulk)
        blocking(Block::disk_bulk, site);
}
DiskScope::~DiskScope()
{
    const auto took_ms = (steady_us() - started_us_) / 1000;
    if (took_ms > 8)
        diag::log("[slow] disk site=%s %u ms", site_, static_cast<unsigned>(took_ms));
}

std::vector<Violation> take_violations()
{
    const std::lock_guard lock(g_seen_mutex);
    return std::exchange(g_violations, {});
}
std::vector<std::string> known_stalls_seen()
{
    const std::lock_guard lock(g_seen_mutex);
    return g_known;
}

void set_checkpoint_hook(CheckpointHook hook)
{
    g_hook.store(hook, std::memory_order_release);
}
void checkpoint(const char *job, const char *point, std::uint64_t id,
                const std::atomic<bool> *cancelled)
{
    if (const auto hook = g_hook.load(std::memory_order_relaxed))
        hook(job, point, id, cancelled);
}
} // namespace ptv::jobs

namespace ptv
{
std::uint64_t CacheGate::queue(const std::string &path, Use use)
{
    const std::lock_guard lock(mutex_);
    turns_[path].push_back({next_, use});
    return next_++;
}
bool CacheGate::wait(const std::string &path, std::uint64_t turn,
                     const std::function<bool()> &cancelled)
{
    jobs::blocking(jobs::Block::wait_turn, "CacheGate::wait");
    for (;;)
    {
        const bool leave = cancelled();
        {
            const std::lock_guard lock(mutex_);
            auto &turns = turns_[path];
            if (!leave && turns.front().number == turn)
                return true;
            if (leave)
            {
                std::erase_if(turns, [&](const Turn &other) { return other.number == turn; });
                if (turns.empty())
                    turns_.erase(path);
                return false;
            }
        }
        platform::sleep_ms(5);
    }
}
bool CacheGate::try_acquire(const std::string &path, Use use)
{
    const std::lock_guard lock(mutex_);
    if (turns_.contains(path))
        return false;
    turns_[path].push_back({next_++, use});
    return true;
}
void CacheGate::release(const std::string &path)
{
    const std::lock_guard lock(mutex_);
    const auto found = turns_.find(path);
    if (found == turns_.end())
        return;
    found->second.pop_front();
    if (found->second.empty())
        turns_.erase(found);
}

bool CacheGate::held(const std::string &path) const
{
    const std::lock_guard lock(mutex_);
    return turns_.contains(path);
}
bool CacheGate::writing(const std::string &path) const
{
    const std::lock_guard lock(mutex_);
    const auto found = turns_.find(path);
    return found != turns_.end() && found->second.front().use == Use::write;
}
void CacheGate::wait_until_free(const std::string &prefix)
{
    jobs::blocking(jobs::Block::wait_free, "CacheGate::wait_until_free");
    for (;;)
    {
        {
            const std::lock_guard lock(mutex_);
            const auto found = turns_.lower_bound(prefix);
            if (found == turns_.end() || !found->first.starts_with(prefix))
                return;
        }
        platform::sleep_ms(5);
    }
}

Disposer::~Disposer()
{
    const jobs::AllowBlocking teardown("~Disposer");
    wait();
}
void Disposer::add(std::shared_ptr<const void> item)
{
    if (item)
        waiting_.push_back(std::move(item));
}
void Disposer::poll()
{
    if (thread_ && done_.load())
    {
        const jobs::KnownStall known("Disposer::poll join");
        platform::thread_join(thread_);
        thread_ = nullptr;
    }
    if (thread_ || waiting_.empty())
        return;
    freeing_.swap(waiting_);
    done_.store(false);
    thread_ = platform::thread_start(work, this, 256u * 1024u, "ptv-free");
    if (!thread_)
        freeing_.clear(); // no worker to be had: here, then
}
void Disposer::wait()
{
    if (thread_)
        platform::thread_join(thread_);
    thread_ = nullptr;
    freeing_.clear();
    waiting_.clear();
}
void *Disposer::work(void *self)
{
    auto &disposer = *static_cast<Disposer *>(self);
    disposer.freeing_.clear();
    disposer.done_.store(true);
    return nullptr;
}
} // namespace ptv
