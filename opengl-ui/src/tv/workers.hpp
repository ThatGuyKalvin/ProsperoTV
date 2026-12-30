// ProsperoTV - What the background workers share: turns at the cache files, and freeing.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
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

// A point a worker passes, for tests to hold it at. No hook (the console): one relaxed load.
using CheckpointHook = void (*)(const char *job, const char *point, std::uint64_t id,
                                const std::atomic<bool> *cancelled);
void set_checkpoint_hook(CheckpointHook hook);
void checkpoint(const char *job, const char *point, std::uint64_t id = 0,
                const std::atomic<bool> *cancelled = nullptr);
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

// Frees long lists away from the frame loop. Frame loop only.
class Disposer
{
  public:
    ~Disposer();
    void add(std::shared_ptr<const void> item);
    void poll();
    // Something is still in memory: a new long list waits for it.
    bool busy() const
    {
        return thread_ != nullptr || !waiting_.empty();
    }
    void wait();

  private:
    static void *work(void *self);
    std::vector<std::shared_ptr<const void>> waiting_, freeing_;
    std::atomic<bool> done_{false};
    void *thread_ = nullptr;
};
} // namespace ptv
