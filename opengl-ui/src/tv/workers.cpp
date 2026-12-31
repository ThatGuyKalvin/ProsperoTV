// ProsperoTV - What the background workers share: turns at the cache files, and freeing.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/workers.hpp"

#ifndef TV_ASSERT_UI_THREAD
#define TV_ASSERT_UI_THREAD 0 // abort on a poll() inside an admission pass
#endif
#include "tv/diag.hpp"
#include "tv/platform.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <memory>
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
std::vector<std::string> *g_watched = nullptr; // tests: watch_known_stalls()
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
    if (g_watched != nullptr &&
        std::find(g_watched->begin(), g_watched->end(), site) == g_watched->end())
        g_watched->emplace_back(site);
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
void watch_known_stalls(std::vector<std::string> *sites)
{
    const std::lock_guard lock(g_seen_mutex);
    g_watched = sites;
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

// ---- background jobs ----
namespace
{
constexpr std::size_t kKiB = 1024u, kMiB = 1024u * 1024u;
// name, stack, network slot, big results, decoder, requests, on close
constexpr ClassInfo kClasses[] = {
    {"iptv-catalog", 4 * kMiB, true, true, false, false, OnClose::interrupt},    // channels
    {"ptv-vod", 2 * kMiB, true, true, false, false, OnClose::interrupt},         // home_episode
    {"ptv-vod", 2 * kMiB, true, true, false, false, OnClose::interrupt},         // on_demand
    {"ptv-vod", 2 * kMiB, true, true, false, false, OnClose::interrupt},         // search
    {"ptv-vod", 2 * kMiB, true, false, false, false, OnClose::cancel},           // details
    {"ptv-vod", 2 * kMiB, false, true, false, false, OnClose::interrupt},        // list_read
    {"ptv-vod", 2 * kMiB, false, true, false, false, OnClose::interrupt},        // flush
    {"iptv-guide", 2 * kMiB, true, true, false, false, OnClose::interrupt},      // guide
    {"iptv-probe", 512 * kKiB, true, false, false, false, OnClose::cancel},      // address_check
    {"ptv-search", 512 * kKiB, false, true, false, false, OnClose::cancel},      // discovery
    {"ptv-guide-load", 1 * kMiB, false, true, false, false, OnClose::interrupt}, // guide_load
    {"ptv-counts", 512 * kKiB, false, false, false, false, OnClose::interrupt},  // counts
    {"ptv-history", 512 * kKiB, false, false, false, false, OnClose::interrupt}, // history
    {"ptv-programmes", 512 * kKiB, false, true, false, false,
     OnClose::interrupt},                                                        // programme_lookup
    {"ptv-usb", 512 * kKiB, false, false, false, false, OnClose::cancel},        // usb_scan
    {"ptv-open", 512 * kKiB, false, true, false, false, OnClose::interrupt},     // source_open
    {"ptv-results", 512 * kKiB, false, false, false, false, OnClose::interrupt}, // results_load
    {"ptv-check-flush", 512 * kKiB, false, false, false, false, OnClose::finish}, // check_flush
    {"ptv-remove", 512 * kKiB, false, false, false, false, OnClose::finish},      // remove_files
    {"ptv-check", 2 * kMiB, false, false, true, true, OnClose::cancel},           // source_check
    {"ptv-preview", 2 * kMiB, false, false, true, true, OnClose::cancel},         // preview
    {"ptv-image", 1 * kMiB, false, false, false, true, OnClose::cancel},          // image
    {"iptv-record", 2 * kMiB, false, false, false, false, OnClose::finish},       // recording
    {"ptv-portal-link", 2 * kMiB, false, false, false, true, OnClose::cancel},    // portal_link
    {"ptv-share", 2 * kMiB, false, false, false, true, OnClose::cancel},          // share
    {"ptv-group", 512 * kKiB, false, true, false, false, OnClose::interrupt},     // group
    {"ptv-free", 256 * kKiB, false, false, false, false, OnClose::finish},        // free
};
static_assert(std::size(kClasses) == static_cast<std::size_t>(JobClass::count));

std::atomic<std::uint64_t> g_next_job{1};

// A job let go after it ended: its results go on the free worker.
struct ReleaseOnFree
{
    std::shared_ptr<Job> job;
    ~ReleaseOnFree()
    {
        if (job)
            job->release_results();
    }
    explicit ReleaseOnFree(std::shared_ptr<Job> job) : job(std::move(job))
    {
    }
    ReleaseOnFree(const ReleaseOnFree &) = delete;
    ReleaseOnFree &operator=(const ReleaseOnFree &) = delete;
};
} // namespace

const ClassInfo &info(JobClass job_class)
{
    return kClasses[static_cast<std::size_t>(job_class)];
}
namespace
{
// Neither the network turn nor big results: what it frees holds nothing back.
bool small_class(JobClass job_class)
{
    return !info(job_class).network_slot && !info(job_class).big_results;
}
bool cancels_requests(const Job &job)
{
    return job.on_network() || info(job.job_class()).requests;
}
} // namespace

// What outlives the Scheduler while its threads end: they hold it too.
struct Scheduler::Core
{
    mutable std::mutex mutex;
    unsigned alive = 0;
    // Job threads by class, from launch until the trampoline has let go of its job.
    std::array<unsigned, static_cast<std::size_t>(JobClass::count)> live{};
    std::vector<std::shared_ptr<const void>> freeing, freeing_small;
    unsigned big_in_hand = 0; // the free worker's batch of big ones
    bool free_alive = false;
    std::vector<void *> undetached; // joined by shutdown() alone
};

namespace
{
struct Launch
{
    std::shared_ptr<Job> job;
    std::shared_ptr<Scheduler::Core> core;
};

void *free_work(void *argument)
{
    const std::unique_ptr<std::shared_ptr<Scheduler::Core>> held(
        static_cast<std::shared_ptr<Scheduler::Core> *>(argument));
    auto &core = **held;
    for (;;)
    {
        std::vector<std::shared_ptr<const void>> items, small;
        {
            const std::lock_guard lock(core.mutex);
            core.big_in_hand = 0;
            if (core.freeing.empty() && core.freeing_small.empty())
            {
                core.free_alive = false;
                --core.alive;
                return nullptr;
            }
            items.swap(core.freeing);
            small.swap(core.freeing_small);
            core.big_in_hand = static_cast<unsigned>(items.size());
        }
        items.clear();
        small.clear();
    }
}

void detach(Scheduler::Core &core, void *thread, const char *name)
{
    if (platform::thread_detach(thread) == 0)
        return;
    diag::log("[jobs] %s: detach failed; joined at shutdown", name);
    const std::lock_guard lock(core.mutex);
    core.undetached.push_back(thread);
}

// Under core.mutex.
bool freeing_in(const Scheduler::Core &core)
{
    return core.free_alive || !core.freeing.empty() || !core.freeing_small.empty();
}
bool freeing_big_in(const Scheduler::Core &core)
{
    return core.big_in_hand != 0 || !core.freeing.empty();
}

// Freed on the free worker, which starts itself when none is alive.
void dispose_on(const std::shared_ptr<Scheduler::Core> &core, std::shared_ptr<const void> item,
                bool small)
{
    if (!item)
        return;
    {
        const std::lock_guard lock(core->mutex);
        (small ? core->freeing_small : core->freeing).push_back(std::move(item));
        if (core->free_alive)
            return;
        core->free_alive = true;
        ++core->alive;
    }
    const auto &about = info(JobClass::free);
    auto *held = new std::shared_ptr<Scheduler::Core>(core);
    if (void *thread = platform::thread_start(free_work, held, about.stack_bytes, about.name))
    {
        detach(*core, thread, about.name);
        return;
    }
    delete held;
    std::vector<std::shared_ptr<const void>> items, smalls; // no worker to be had: here, then
    {
        const std::lock_guard lock(core->mutex);
        items.swap(core->freeing);
        smalls.swap(core->freeing_small);
        core->free_alive = false;
        --core->alive;
    }
}

// The UI thread is done with a job it copied out of active_. When the job's thread let go of it
// meanwhile, this copy is the last: ~Job goes to the free worker, never the UI thread.
// The thread can still let go between the count and the reset, and ~Job then runs here. That is
// acceptable only because a job's large results never live past run() once let go: they were
// freed by release_results() on its thread, or moved out by the owner that took it in. Only
// small members are left.
void put_down(const std::shared_ptr<Scheduler::Core> &core, std::shared_ptr<Job> &&job)
{
    if (job && job.use_count() == 1)
    {
        const bool small = small_class(job->job_class());
        dispose_on(core, std::move(job), small);
    }
    job.reset();
}
} // namespace

Job::Job(JobClass job_class, std::int64_t source_row, const void *tag)
    : class_(job_class), source_(source_row), tag_(tag), id_(g_next_job.fetch_add(1)),
      request_{[](void *self) { return static_cast<const Job *>(self)->cancelled(); }, this, this},
      store_{[](void *self)
             {
                 const auto *job = static_cast<const Job *>(self);
                 return job->interrupted() || job->cancelled();
             },
             this}
{
}
Job::~Job() = default;

bool Job::cancelled() const
{
    const unsigned flags = flags_.load(std::memory_order_acquire);
    return (flags & flag_let_go) != 0 && (flags & flag_saving) == 0;
}
bool Job::interrupted() const
{
    return interrupted_.load(std::memory_order_acquire);
}
bool Job::checkpoint(const char *at)
{
    jobs::checkpoint(info(class_).name, at, id_, &cancel_flag_);
    return !cancelled();
}
void Job::leave_network()
{
    on_network_.store(false, std::memory_order_release);
}
bool Job::begin_save()
{
    unsigned flags = flags_.load(std::memory_order_acquire);
    do
    {
        if ((flags & flag_let_go) != 0)
            return false;
    } while (!flags_.compare_exchange_weak(flags, flags | flag_saving, std::memory_order_acq_rel));
    return true;
}
bool Job::queued() const
{
    return (flags_.load(std::memory_order_acquire) & flag_queued) != 0 && !ended();
}
bool Job::running() const
{
    return (flags_.load(std::memory_order_acquire) & flag_started) != 0 && !ended();
}
bool Job::saving() const
{
    return (flags_.load(std::memory_order_acquire) & flag_saving) != 0 && !ended();
}
bool Job::let_go() const
{
    return (flags_.load(std::memory_order_acquire) & flag_let_go) != 0;
}
void Job::end_unrun()
{
    flags_.fetch_and(~flag_queued, std::memory_order_acq_rel);
    on_network_.store(false, std::memory_order_release);
    ended_.store(true, std::memory_order_release);
}

Job::Resource::Resource(Job &job) : job_(job)
{
    job_.resources_.fetch_add(1, std::memory_order_acq_rel);
}
Job::Resource::~Resource()
{
    job_.resources_.fetch_sub(1, std::memory_order_acq_rel);
}

void *Job::trampoline(void *argument)
{
    std::shared_ptr<Job> job;
    std::shared_ptr<Scheduler::Core> core;
    {
        const std::unique_ptr<Launch> launch(static_cast<Launch *>(argument));
        job = std::move(launch->job);
        core = std::move(launch->core);
    }
    const char *name = info(job->class_).name;
    (void)job->checkpoint(point::start);
    job->ran_.store(true, std::memory_order_release);
    job->run();
    if (const auto left = job->resources(); left != 0)
    {
        diag::log("[jobs] %s ended its run holding %u resource(s)", name, left);
        if (mode() == Mode::abort)
        {
            if (const auto flush = g_flush.load())
                flush();
            std::abort();
        }
    }
    // A cancel() from here on hands the results to the free worker instead.
    if ((job->flags_.fetch_or(flag_finishing, std::memory_order_acq_rel) & flag_let_go) != 0)
        job->release_results();
    (void)job->checkpoint(point::end);
    job->on_network_.store(false, std::memory_order_release);
    const auto live = static_cast<std::size_t>(job->class_);
    job->ended_.store(true, std::memory_order_release);
    job.reset(); // ~Job may run here, and is counted as alive
    {
        const std::lock_guard lock(core->mutex);
        --core->alive;
        --core->live[live];
    }
    return nullptr;
}

template <class Test> unsigned Scheduler::count_started(Test test) const
{
    unsigned count = 0;
    if (pass_ != nullptr)
    {
        for (std::size_t i = 0; i < pass_->started.jobs.size(); ++i)
            count += test(*pass_->started.jobs[i], pass_->on_network[i]) ? 1u : 0u;
        return count;
    }
    for (const auto &weak : active_)
    {
        auto job = weak.lock();
        if (job && !job->ended() && test(*job, job->on_network()))
            ++count;
        put_down(core_, std::move(job));
    }
    return count;
}
Scheduler::Started::~Started()
{
    for (auto &job : jobs)
        put_down(core, std::move(job));
}
Scheduler::Started Scheduler::started() const
{
    Started started(core_);
    for (const auto &weak : active_)
    {
        auto job = weak.lock();
        if (job && !job->ended())
            started.jobs.push_back(std::move(job));
        else
            put_down(core_, std::move(job));
    }
    return started;
}

bool View::network_free(const void *except_tag) const
{
    return scheduler_->count_started(
               [&](const Job &job, bool on_network) {
                   return on_network && (except_tag == nullptr || job.tag() != except_tag);
               }) == 0;
}
unsigned View::queued(JobClass job_class) const
{
    return static_cast<unsigned>(std::count_if(scheduler_->queue_.begin(), scheduler_->queue_.end(),
                                               [&](const auto &job)
                                               { return job->job_class() == job_class; }));
}
unsigned View::running(JobClass job_class) const
{
    return scheduler_->count_started([&](const Job &job, bool)
                                     { return job.job_class() == job_class && !job.let_go(); });
}
unsigned View::stopping(JobClass job_class) const
{
    return scheduler_->count_started([&](const Job &job, bool)
                                     { return job.job_class() == job_class && job.let_go(); });
}
unsigned View::stopping() const
{
    return scheduler_->count_started([](const Job &job, bool) { return job.let_go(); });
}
unsigned View::stopping_off_network(JobClass job_class) const
{
    return scheduler_->count_started(
        [&](const Job &job, bool on_network)
        { return job.job_class() == job_class && job.let_go() && (job.saving() || !on_network); });
}
unsigned View::stopping_with(bool ClassInfo::*flag) const
{
    return scheduler_->count_started([&](const Job &job, bool)
                                     { return info(job.job_class()).*flag && job.let_go(); });
}
unsigned View::touching(std::string_view prefix) const
{
    return scheduler_->count_started(
        [&](const Job &job, bool)
        {
            return std::any_of(job.files().begin(), job.files().end(),
                               [&](const std::string &file) { return file.starts_with(prefix); });
        });
}
unsigned View::holding(JobClass job_class, std::string_view prefix) const
{
    const auto holds = [&](const Job &job, bool = false)
    {
        return job.job_class() == job_class && !job.ended() &&
               std::any_of(job.files().begin(), job.files().end(),
                           [&](const std::string &file) { return file.starts_with(prefix); });
    };
    return scheduler_->count_started(holds) +
           static_cast<unsigned>(std::count_if(scheduler_->queue_.begin(), scheduler_->queue_.end(),
                                               [&](const auto &job) { return holds(*job); }));
}
bool View::freeing() const
{
    const auto *pass = scheduler_->pass_;
    return pass != nullptr ? pass->freeing : scheduler_->freeing();
}
bool View::freeing_big() const
{
    const auto *pass = scheduler_->pass_;
    return pass != nullptr ? pass->freeing_big : scheduler_->freeing_big();
}

Scheduler::Scheduler(Policy *policy) : policy_(policy), core_(std::make_shared<Core>())
{
}
Scheduler::~Scheduler()
{
    shutdown();
}

std::uint64_t Scheduler::submit(std::shared_ptr<Job> job, std::vector<std::string> files)
{
    if (!job)
        return 0;
    job->files_ = std::move(files);
    job->sequence_ = sequence_++;
    job->flags_.fetch_or(Job::flag_queued, std::memory_order_acq_rel);
    const auto id = job->id();
    queue_.push_back(std::move(job));
    return id;
}
void Scheduler::run_now(std::shared_ptr<Job> job, std::vector<std::string> files)
{
    if (!job)
        return;
    job->files_ = std::move(files);
    if (shut_)
    {
        job->end_unrun(); // after shutdown() nothing starts
        return;
    }
    launch(job);
}

void Scheduler::unqueue(const Job &job)
{
    std::erase_if(queue_, [&](const auto &queued) { return queued.get() == &job; });
}

void Scheduler::cancel(const std::shared_ptr<Job> &job)
{
    if (!job)
        return;
    if (job->ended())
    {
        if ((job->flags_.fetch_or(Job::flag_let_go) & Job::flag_let_go) == 0 && job->ran())
            dispose(std::make_shared<ReleaseOnFree>(job), small_class(job->job_class()));
        return;
    }
    const unsigned before = job->flags_.fetch_or(Job::flag_let_go, std::memory_order_acq_rel);
    if ((before & Job::flag_let_go) != 0)
        return;
    if ((before & Job::flag_saving) == 0)
        job->cancel_flag_.store(true, std::memory_order_release);
    if ((before & Job::flag_queued) != 0 && (before & Job::flag_started) == 0)
    {
        unqueue(*job);
        job->end_unrun();
        return;
    }
    if ((before & Job::flag_finishing) != 0)
    {
        // past its own release_results()
        dispose(std::make_shared<ReleaseOnFree>(job), small_class(job->job_class()));
        return;
    }
    if (cancels_requests(*job))
        platform::network_cancel(job.get());
}
void Scheduler::cancel_class(JobClass job_class, std::int64_t source)
{
    Started chosen(core_);
    auto all = started();
    all.jobs.insert(all.jobs.end(), queue_.begin(), queue_.end());
    for (const auto &job : all.jobs)
        if (job->job_class() == job_class && (source == 0 || job->source() == source))
            chosen.jobs.push_back(job);
    for (const auto &job : chosen.jobs)
        if (!job->ended())
            cancel(job);
}
void Scheduler::interrupt(std::string_view prefix)
{
    auto all = started();
    all.jobs.insert(all.jobs.end(), queue_.begin(), queue_.end());
    for (const auto &job : all.jobs)
        if (std::any_of(job->files_.begin(), job->files_.end(),
                        [&](const std::string &file) { return file.starts_with(prefix); }))
            job->interrupted_.store(true, std::memory_order_release);
}
void Scheduler::interrupt_one(const std::shared_ptr<Job> &job)
{
    if (job)
        job->interrupted_.store(true, std::memory_order_release);
}

void Scheduler::resend_cancels()
{
    for (const auto &job : started().jobs)
        if (job->let_go() && cancels_requests(*job))
            platform::network_cancel(job.get());
}

void Scheduler::poll()
{
#if TV_ASSERT_UI_THREAD
    if (pass_ != nullptr)
    {
        std::fprintf(stderr, "[jobs] poll() inside an admission pass\n");
        std::abort();
    }
#endif
    std::erase_if(active_,
                  [&](const auto &weak)
                  {
                      auto job = weak.lock();
                      const bool gone = !job || job->ended();
                      put_down(core_, std::move(job));
                      return gone;
                  });
    resend_cancels();
    if (policy_ != nullptr)
        for (const auto &job : started().jobs)
            if (!job->let_go() && policy_->cancel_running(*job, view()))
                cancel(job);
    if (queue_.empty())
        return;
    // Before `waiting`, so it goes last: a job started here that ended is the pass's to put down.
    Pass pass{started(), {}};
    for (const auto &job : pass.started.jobs)
        pass.on_network.push_back(job->on_network());
    {
        const std::lock_guard lock(core_->mutex);
        pass.freeing = freeing_in(*core_);
        pass.freeing_big = freeing_big_in(*core_);
    }
    auto waiting = queue_;
    std::stable_sort(waiting.begin(), waiting.end(),
                     [&](const auto &first, const auto &second)
                     {
                         const auto a = policy_ ? policy_->order(*first) : 0u;
                         const auto b = policy_ ? policy_->order(*second) : 0u;
                         return a != b ? a < b : first->sequence_ < second->sequence_;
                     });
    struct Scope
    {
        Pass *&slot;
        Pass *saved;
        ~Scope()
        {
            slot = saved;
        }
    } const scope{pass_, std::exchange(pass_, &pass)};
    for (const auto &job : waiting)
        if (admits(*job))
            admit_one(job);
}
void Scheduler::admit_now(std::shared_ptr<Job> job)
{
    if (job && admits(*job))
        admit_one(job);
}
// Closed: only what runs on through a close (a recording, a removal) is let in.
bool Scheduler::admits(const Job &job) const
{
    return admits(job.job_class());
}
bool Scheduler::admits(JobClass job_class) const
{
    // Held (storage): a removal still goes, as it touches only a removed source's files.
    return !shut_ && (!held_ || job_class == JobClass::remove_files) &&
           (!closed_ || info(job_class).on_close == OnClose::finish);
}
void Scheduler::admit_one(std::shared_ptr<Job> job)
{
    if (!job->queued())
        return;
    const auto admit = policy_ ? policy_->admit(*job, view()) : Admit::start;
    if (admit == Admit::wait)
        return;
    if (admit == Admit::drop)
    {
        unqueue(*job);
        job->end_unrun();
        return;
    }
    if (info(job->job_class()).network_slot && !view().network_free(job->tag()))
        return;
    unqueue(*job);
    launch(job);
}

void Scheduler::launch(std::shared_ptr<Job> job)
{
    if (!job->admitted())
    {
        job->end_unrun();
        return;
    }
    const auto &about = info(job->job_class());
    job->on_network_.store(about.network_slot, std::memory_order_release);
    job->flags_.fetch_or(Job::flag_started, std::memory_order_acq_rel);
    job->flags_.fetch_and(~Job::flag_queued, std::memory_order_acq_rel);
    active_.push_back(job);
    const auto live = static_cast<std::size_t>(job->job_class());
    {
        const std::lock_guard lock(core_->mutex);
        ++core_->alive;
        ++core_->live[live];
    }
    auto launch = std::make_unique<Launch>(Launch{job, core_});
    void *thread =
        platform::thread_start(&Job::trampoline, launch.get(), about.stack_bytes, about.name);
    if (thread == nullptr)
    {
        launch.reset();
        diag::log("[jobs] %s: no thread", about.name);
        {
            const std::lock_guard lock(core_->mutex);
            --core_->alive;
            --core_->live[live];
        }
        job->end_unrun();
        return;
    }
    (void)launch.release(); // the thread's now
    detach(*core_, thread, about.name);
    if (pass_ != nullptr)
    {
        pass_->started.jobs.push_back(job);
        pass_->on_network.push_back(about.network_slot);
    }
}

void Scheduler::close()
{
    closed_ = true;
    for (const auto &job : started().jobs)
    {
        switch (info(job->job_class()).on_close)
        {
        case OnClose::cancel:
            cancel(job);
            break;
        case OnClose::interrupt:
            job->interrupted_.store(true, std::memory_order_release);
            break;
        case OnClose::finish:
            break;
        }
    }
}
void Scheduler::open()
{
    closed_ = false;
}
void Scheduler::hold_admission(bool on)
{
    held_ = on;
}

void Scheduler::dispose(std::shared_ptr<const void> item, bool small)
{
    dispose_on(core_, std::move(item), small);
}
bool Scheduler::freeing() const
{
    const std::lock_guard lock(core_->mutex);
    return freeing_in(*core_);
}
bool Scheduler::freeing_big() const
{
    const std::lock_guard lock(core_->mutex);
    return freeing_big_in(*core_);
}

unsigned Scheduler::alive() const
{
    const std::lock_guard lock(core_->mutex);
    return core_->alive;
}
unsigned Scheduler::alive_with(bool ClassInfo::*flag) const
{
    unsigned count = 0;
    const std::lock_guard lock(core_->mutex);
    for (std::size_t i = 0; i < core_->live.size(); ++i)
        if (info(static_cast<JobClass>(i)).*flag)
            count += core_->live[i];
    return count;
}
std::string Scheduler::alive_names() const
{
    std::string names;
    const auto add = [&](const char *name, unsigned count)
    {
        if (count == 0)
            return;
        names += (names.empty() ? "" : ", ") + std::string(name);
        if (count > 1)
            names += " x" + std::to_string(count);
    };
    const std::lock_guard lock(core_->mutex);
    for (std::size_t i = 0; i < core_->live.size(); ++i)
        add(info(static_cast<JobClass>(i)).name, core_->live[i]);
    add(info(JobClass::free).name, core_->free_alive ? 1u : 0u);
    return names;
}
Scheduler::Stats Scheduler::stats() const
{
    Stats stats{static_cast<unsigned>(queue_.size()), 0, 0, 0, alive(), sequence_};
    for (const auto &job : started().jobs)
    {
        ++(job->let_go() ? stats.stopping : stats.running);
        stats.saving += job->saving() ? 1u : 0u;
    }
    return stats;
}

void Scheduler::shutdown()
{
    closed_ = shut_ = true;
    for (const auto &job : std::exchange(queue_, {}))
        job->end_unrun();
    for (const auto &job : started().jobs)
    {
        job->interrupted_.store(true, std::memory_order_release);
        cancel(job);
    }
    const AllowBlocking teardown("shutdown");
    for (unsigned slept_ms = 0; alive() != 0; slept_ms += 5)
    {
        if (slept_ms != 0 && slept_ms % 5000 == 0)
            diag::log("[jobs] shutdown waits for %s", alive_names().c_str());
        resend_cancels();
        platform::sleep_ms(5);
    }
    std::vector<void *> undetached;
    {
        const std::lock_guard lock(core_->mutex);
        undetached.swap(core_->undetached);
    }
    for (void *thread : undetached)
        platform::thread_join(thread);
    active_.clear();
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

} // namespace ptv
