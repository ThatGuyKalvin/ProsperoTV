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
