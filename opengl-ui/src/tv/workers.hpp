// ProsperoTV - What the background workers share: turns at the cache files, and freeing.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "iptv_http.h"
#include "iptv_store.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ptv::jobs
{
// What the UI thread must not wait for. Each wait and bulk read says what it is first.
enum class Block : std::uint8_t
{
    join,
    sleep,
    wait_turn,
    wait_free,
    disk_bulk,
};
// off: nothing is checked (console release). log: a "[stall]" line. record: kept for
// take_violations() (test fixtures). abort: the line, then abort() (TV_ASSERT_UI_THREAD, host
// tools).
enum class Mode : std::uint8_t
{
    off,
    log,
    record,
    abort,
};
// small: one statement, or a few rows. bulk: a whole list or file.
enum class Disk : std::uint8_t
{
    small,
    bulk,
};
void set_mode(Mode mode);
Mode mode();
// The calling thread is the UI thread from now on.
void mark_ui_thread();
bool on_ui_thread();
// Called before every wait. Nothing off the UI thread, or inside AllowBlocking or KnownStall.
void blocking(Block what, const char *site);
// Runs before abort(), to write out the logs.
void set_before_abort(void (*flush)());
const char *name(Block what);

// Teardown only: what waits here belongs to the end of Model's lifetime.
class AllowBlocking
{
  public:
    explicit AllowBlocking(const char *why);
    ~AllowBlocking();
    AllowBlocking(const AllowBlocking &) = delete;
    AllowBlocking &operator=(const AllowBlocking &) = delete;

  private:
    bool counted_;
};
// A wait on the UI thread that is known and not fixed yet: a "[stall] known" line, never a
// failure. The site names it, so a test can tell which are left.
class KnownStall
{
  public:
    explicit KnownStall(const char *site);
    ~KnownStall();
    KnownStall(const KnownStall &) = delete;
    KnownStall &operator=(const KnownStall &) = delete;

  private:
    bool counted_;
};
// Disk work, timed in every build: over 8 ms writes "[slow] disk". Bulk work on the UI thread
// outside KnownStall is a violation.
class DiskScope
{
  public:
    DiskScope(Disk kind, const char *site);
    ~DiskScope();
    DiskScope(const DiskScope &) = delete;
    DiskScope &operator=(const DiskScope &) = delete;

  private:
    const char *site_;
    std::int64_t started_us_; // steady_clock, not the clock tests set
};

struct Violation
{
    Block what;
    std::string site;
    std::string callers; // host, Mode::record: the frames that called the wait, one a line
};
std::vector<Violation> take_violations();
// Every KnownStall site met on the UI thread so far, once each, in order.
std::vector<std::string> known_stalls_seen();
// Tests: each KnownStall site met from now on, once each, is added to `sites`; nullptr stops.
void watch_known_stalls(std::vector<std::string> *sites);

// A point a worker passes, for tests to hold it at. No hook (the console): one relaxed load.
using CheckpointHook = void (*)(const char *job, const char *point, std::uint64_t id,
                                const std::atomic<bool> *cancelled);
void set_checkpoint_hook(CheckpointHook hook);
void checkpoint(const char *job, const char *point, std::uint64_t id = 0,
                const std::atomic<bool> *cancelled = nullptr);

// ---- background jobs ----
// What a job is, for its thread, its admission and what close() does to it.
enum class JobClass : std::uint8_t
{
    channels,
    home_episode,
    on_demand,
    search,
    details,
    list_read,
    flush,
    guide,
    address_check,
    discovery,
    guide_load,
    counts,
    history,
    programme_lookup,
    usb_scan,
    check_flush,
    remove_files,
    source_check,
    preview,
    art,
    recording,
    portal_link,
    share,
    free,
    count,
};
// Art jobs (ArtService, and Model's admission): at most kArtJobs not let go, kArtLiveJobs alive.
inline constexpr unsigned kArtJobs = 3, kArtLiveJobs = 4;
// finish: runs on. interrupt: saves end early, the old file stays. cancel: let go.
enum class OnClose : std::uint8_t
{
    cancel,
    interrupt,
    finish,
};
struct ClassInfo
{
    const char *name; // the thread's, and the job's at its checkpoints
    std::size_t stack_bytes;
    bool network_slot; // holds the app's one network turn from its start
    bool big_results;
    bool decoder;
    bool requests; // HTTP requests without the network turn: cancels reach them too
    OnClose on_close;
};
const ClassInfo &info(JobClass job_class);
enum class Admit : std::uint8_t
{
    wait,
    start,
    drop,
};
namespace point
{
inline constexpr const char start[] = "start", end[] = "end", network_left[] = "network.left",
                            save_begin[] = "save.begin", file_wait[] = "file.wait",
                            read_open[] = "read.open", read_rows[] = "read.rows", parse[] = "parse",
                            save_swap[] = "save.swap", batch[] = "batch", frame[] = "frame";
}

class Scheduler;
// One piece of background work on a thread of its own. Before run() returns it gives back every
// external resource it took (connections, decoders, file turns): members hold memory only.
class Job
{
  public:
    explicit Job(JobClass job_class, std::int64_t source_row = 0, const void *tag = nullptr);
    virtual ~Job();
    Job(const Job &) = delete;
    Job &operator=(const Job &) = delete;
    // Worker.
    virtual void run() = 0;
    // UI thread, just before the thread starts. False drops the job unrun.
    virtual bool admitted()
    {
        return true;
    }
    // Worker, after run(), when the owner let the job go; or the free worker.
    virtual void release_results()
    {
    }

    // ---- worker side ----
    // Let go, and not saving yet.
    bool cancelled() const;
    // interrupt() or close(): ends saves too.
    bool interrupted() const;
    // A point tests can hold the job at. False once cancelled.
    bool checkpoint(const char *point);
    void leave_network();
    // Running to saving; false when it was let go first.
    bool begin_save();
    // Owner this, cancelled() as the predicate.
    const iptv::http::RequestControl &request() const
    {
        return request_;
    }
    // interrupted() || cancelled().
    const iptv::StoreControl &store() const
    {
        return store_;
    }
    // Counts an external resource while it is held; none may be left when run() returns.
    class Resource
    {
      public:
        explicit Resource(Job &job);
        ~Resource();
        Resource(const Resource &) = delete;
        Resource &operator=(const Resource &) = delete;

      private:
        Job &job_;
    };
    unsigned resources() const
    {
        return resources_.load(std::memory_order_acquire);
    }

    // ---- either side ----
    // Results are readable; set after run() returns, or when it ended unrun.
    bool ended() const
    {
        return ended_.load(std::memory_order_acquire);
    }
    bool queued() const;
    bool running() const; // started, not ended, let go or not
    bool saving() const;
    bool on_network() const
    {
        return on_network_.load(std::memory_order_acquire);
    }
    bool let_go() const;
    // run() was called.
    bool ran() const
    {
        return ran_.load(std::memory_order_acquire);
    }
    std::uint64_t id() const
    {
        return id_;
    }
    JobClass job_class() const
    {
        return class_;
    }
    std::int64_t source() const
    {
        return source_;
    }
    const void *tag() const
    {
        return tag_;
    }
    const std::vector<std::string> &files() const
    {
        return files_;
    }

  private:
    friend class Scheduler;
    static void *trampoline(void *launch);
    void end_unrun();
    enum Flag : unsigned
    {
        flag_queued = 1u,
        flag_started = 2u,
        flag_let_go = 4u,
        flag_saving = 8u,
        flag_finishing = 16u,
    };
    const JobClass class_;
    const std::int64_t source_;
    const void *const tag_;
    const std::uint64_t id_;
    std::uint64_t sequence_ = 0; // submit order
    std::vector<std::string> files_;
    std::atomic<unsigned> flags_{0};
    std::atomic<bool> ended_{false}, ran_{false}, on_network_{false}, interrupted_{false};
    std::atomic<bool> cancel_flag_{false}; // cancelled(), for the checkpoint hook
    std::atomic<unsigned> resources_{0};
    iptv::http::RequestControl request_;
    iptv::StoreControl store_;
};

// What the scheduler holds, for admission. UI thread.
class View
{
  public:
    explicit View(const Scheduler &scheduler) : scheduler_(&scheduler)
    {
    }
    // Nobody holds the network turn but `except_tag`'s jobs; let-go holders count.
    bool network_free(const void *except_tag = nullptr) const;
    unsigned queued(JobClass job_class) const;
    unsigned running(JobClass job_class) const;  // not let go
    unsigned stopping(JobClass job_class) const; // let go, not ended
    unsigned stopping() const;
    // Let go, not ended, of the classes with `flag`.
    unsigned stopping_with(bool ClassInfo::*flag) const;
    // Started jobs, let go or not, with a file that starts so.
    unsigned touching(std::string_view prefix) const;
    bool freeing() const;
    // Freeing what was not disposed as small.
    bool freeing_big() const;

  private:
    const Scheduler *scheduler_;
};

// Model's rules for its jobs (model_jobs.cpp). UI thread, inside Scheduler::poll().
class Policy
{
  public:
    virtual Admit admit(const Job &job, const View &view) = 0;
    virtual bool cancel_running(const Job &job, const View &view) = 0;
    // rank << 16 | source position; lower first.
    virtual std::uint32_t order(const Job &job) const = 0;

  protected:
    ~Policy() = default;
};

// Starts admitted jobs on detached threads and never waits for one, but in shutdown().
// UI thread, except dispose() and freeing().
class Scheduler
{
  public:
    explicit Scheduler(Policy *policy);
    ~Scheduler(); // shutdown()
    Scheduler(const Scheduler &) = delete;
    Scheduler &operator=(const Scheduler &) = delete;
    std::uint64_t submit(std::shared_ptr<Job> job, std::vector<std::string> files = {});
    // Starts at once: no admission, close() or a hold ignored. After shutdown() it ends unrun.
    void run_now(std::shared_ptr<Job> job, std::vector<std::string> files = {});
    // Never waits. Queued: ended unrun. Running: let go, its requests cancelled. Ended: handed
    // to the free worker.
    void cancel(const std::shared_ptr<Job> &job);
    void cancel_class(JobClass job_class, std::int64_t source = 0);
    // Jobs with a file that starts so; empty: all with a file. Queued ones too.
    void interrupt(std::string_view prefix = {});
    // This job alone: its saves end early.
    void interrupt_one(const std::shared_ptr<Job> &job);
    // Re-sends cancels, cancels by the policy, admits. Never waits.
    void poll();
    // What poll() does for this queued job alone, now: for an owner that started its work at
    // once before it was a job. Never waits. It skips the queue's order, so it is only for a
    // class that would come first anyway (rank 0), or one whose admission rules out every job
    // ranked before it.
    void admit_now(std::shared_ptr<Job> job); // by value: the owner's slot may move meanwhile
    // network_cancel() again for each job let go and still on the network.
    void resend_cancels();
    // OnClose for each running job; until open() only OnClose::finish classes are admitted.
    // Returns at once.
    void close();
    void open();
    bool closed() const
    {
        return closed_;
    }
    void hold_admission(bool on); // all but remove_files
    // Not closed, held or shut to this class.
    bool admits(JobClass job_class) const;
    // Freed on the free worker, which starts itself; any thread. small: a job of a small class
    // or what it holds, which freeing_big() leaves out.
    void dispose(std::shared_ptr<const void> item, bool small = false);
    bool freeing() const;
    bool freeing_big() const;
    View view() const
    {
        return View(*this);
    }
    // Live threads: jobs and the free worker.
    unsigned alive() const;
    // Job threads of the class, until each has let go of its job.
    unsigned alive(JobClass job_class) const;
    // Job threads of the classes with `flag`, until each has let go of its job (~Job included).
    unsigned alive_with(bool ClassInfo::*flag) const;
    // The live threads by name, for the log: "ptv-vod x2, ptv-free".
    std::string alive_names() const;
    // Bytes jobs reserve until they end (an art job's download, decode and output), any thread:
    // what ending them could free, for the player's start.
    const std::shared_ptr<std::atomic<std::size_t>> &reserve_counter() const
    {
        return reserved_;
    }
    std::size_t reserved_bytes() const
    {
        return reserved_->load(std::memory_order_relaxed);
    }
    struct Stats
    {
        unsigned queued, running, stopping, saving, alive;
        std::uint64_t submitted; // since the scheduler was made
    };
    Stats stats() const;
    // Interrupts and cancels all, then sleeps until alive() is 0. The only wait.
    void shutdown();

    struct Core;

  private:
    friend class View;
    void launch(std::shared_ptr<Job> job);
    void admit_one(std::shared_ptr<Job> job);
    void unqueue(const Job &job);
    bool admits(const Job &job) const;
    // Copies the UI thread holds for a moment. A copy left the last owner, because the job's
    // thread let go of it meanwhile, is freed on the free worker: ~Job never runs on the UI thread.
    struct Started
    {
        explicit Started(std::shared_ptr<Core> core) : core(std::move(core))
        {
        }
        ~Started();
        Started(Started &&) = default;
        Started &operator=(Started &&) = delete;
        Started(const Started &) = delete;
        Started &operator=(const Started &) = delete;
        std::vector<std::shared_ptr<Job>> jobs;
        std::shared_ptr<Core> core;
    };
    // Started and not gone; a job whose last owner was its thread is gone when it ends.
    Started started() const;
    // What one admission pass decides against: the started jobs, their network flags and the
    // free worker, read in turn as it begins and fixed from then on; the jobs it starts are
    // added. A job that ends meanwhile counts until the next poll(): one frame later, on purpose.
    // Held here, each lives until the pass ends.
    struct Pass
    {
        Started started;
        std::vector<bool> on_network; // by started.jobs
        bool freeing = false, freeing_big = false;
    };
    // test(job, on_network): started jobs not ended, or the pass's.
    template <class Test> unsigned count_started(Test test) const;
    Policy *policy_;
    std::shared_ptr<Core> core_;
    std::shared_ptr<std::atomic<std::size_t>> reserved_ =
        std::make_shared<std::atomic<std::size_t>>(0);
    std::vector<std::shared_ptr<Job>> queue_;
    std::vector<std::weak_ptr<Job>> active_; // weak: ~Job runs on its thread, not here
    std::uint64_t sequence_ = 0;
    Pass *pass_ = nullptr; // inside poll()'s admission
    bool closed_ = false, held_ = false, shut_ = false;
};
} // namespace ptv::jobs

namespace ptv
{
// One owner per cache file, readers included, first come first served.
// Order for every worker: the network slot (granted by Model::poll) is left before any turn is
// waited for; then the turn to write a list (staging()), then the file itself. A new list joins
// the queue while still on the network, so nothing fetched after it goes into the old file. A
// whole list is written beside the old one, which is read meanwhile: the file is held for the
// swap alone.
class CacheGate
{
  public:
    static std::string staging(const std::string &path)
    {
        return path + ".new";
    }
    enum class Use
    {
        read,
        write,
    };
    // A place in the queue, for wait() alone: it always takes it or gives it up.
    std::uint64_t queue(const std::string &path, Use use = Use::read);
    // Workers only: waits its turn. False (and not held) once `cancelled` says so.
    bool wait(const std::string &path, std::uint64_t turn, const std::function<bool()> &cancelled);
    bool acquire(const std::string &path, const std::function<bool()> &cancelled,
                 Use use = Use::read)
    {
        return wait(path, queue(path, use), cancelled);
    }
    // The frame loop never waits: false when somebody has the file or waits for it.
    bool try_acquire(const std::string &path, Use use = Use::read);
    void release(const std::string &path);
    // Somebody has the file now.
    bool held(const std::string &path) const;
    // Whoever has it writes it.
    bool writing(const std::string &path) const;
    // Blocks until nobody has a file whose name begins so: for deleting them only.
    void wait_until_free(const std::string &prefix);

  private:
    mutable std::mutex mutex_;
    struct Turn
    {
        std::uint64_t number = 0;
        Use use = Use::read;
    };
    std::uint64_t next_ = 0;
    std::map<std::string, std::deque<Turn>> turns_; // the first one owns the file
};

// A file held until the end of the scope; no gate (a library on its own) lets everyone in.
class CacheTurn
{
  public:
    CacheTurn(CacheGate *gate, std::string path, const std::function<bool()> &cancelled,
              CacheGate::Use use = CacheGate::Use::read)
        : gate_(gate), path_(std::move(path)),
          held_(gate ? gate->acquire(path_, cancelled, use) : !cancelled())
    {
    }
    // The one queue() gave.
    CacheTurn(CacheGate *gate, std::string path, std::uint64_t turn,
              const std::function<bool()> &cancelled)
        : gate_(gate), path_(std::move(path)),
          held_(gate ? gate->wait(path_, turn, cancelled) : !cancelled())
    {
    }
    // Takes the turn only if it is free now.
    CacheTurn(CacheGate *gate, std::string path, CacheGate::Use use = CacheGate::Use::read)
        : gate_(gate), path_(std::move(path)), held_(!gate || gate->try_acquire(path_, use))
    {
    }
    ~CacheTurn()
    {
        if (gate_ && held_)
            gate_->release(path_);
    }
    CacheTurn(const CacheTurn &) = delete;
    CacheTurn &operator=(const CacheTurn &) = delete;
    explicit operator bool() const
    {
        return held_;
    }

  private:
    CacheGate *gate_;
    std::string path_;
    bool held_;
};
} // namespace ptv
