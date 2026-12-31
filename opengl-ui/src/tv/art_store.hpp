// ProsperoTV - The art kept on disk: pictures, failures and winners in one per-profile file.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "tv/art_port.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;

namespace ptv
{
// <cache>/prosperotv-art.sqlite3: a cache, deleted at any time, never in a backup. One
// connection behind a mutex, art jobs only; it opens in the first job that asks. Damage is found
// as statements meet it: the file is deleted and made again, once a session. A full drive
// evicts to make room, else stops writes for a few minutes; a read failure makes it
// memory-only. art_winner has no cap of its own yet (3o/4k: one row a group and role).
class ArtStore final : public ArtDiskPort
{
  public:
    static constexpr const char *kFile = "prosperotv-art.sqlite3";
    struct Options
    {
        std::uint64_t cap_bytes = 150'000'000; // pictures, evicted least recently used first
        unsigned fail_cap = 20'000, fail_trim = 1'000;
        unsigned max_pages = 0;    // tests: a full drive at this many pages
        const char *vfs = nullptr; // tests: a file system that fails on demand
    };
    // Writes stop this long after a full drive or a write error that eviction did not cure.
    static constexpr std::uint64_t kWritePauseUs = 3u * 60u * 1000000u;
    // A key's `used` moves at most this often (seconds); touched keys wait for the next write,
    // or for kTouchBatch of them.
    static constexpr std::int64_t kUsedEvery = 15 * 60;
    static constexpr std::size_t kTouchBatch = 32;
    // Free pages past this are given back to the drive, at most kVacuumPages a write.
    static constexpr std::uint64_t kVacuumBytes = 8u * 1024u * 1024u;
    static constexpr unsigned kVacuumPages = 2048;

    explicit ArtStore(std::string directory) : ArtStore(std::move(directory), Options{})
    {
    }
    ArtStore(std::string directory, Options options);
    ~ArtStore() override;
    ArtStore(const ArtStore &) = delete;
    ArtStore &operator=(const ArtStore &) = delete;

    std::optional<ArtBlob> get(std::string_view key, ArtRole role, const jobs::Job &job) override;
    void put(std::string_view key, ArtRole role, const ArtBlob &blob,
             const jobs::Job &job) override;
    std::optional<ArtFail> failed(std::string_view key, const jobs::Job &job) override;
    void fail_many(std::span<const ArtFailure> fails, const jobs::Job &job) override;
    void fail(std::string_view key, const ArtFail &fail, const jobs::Job &job)
    {
        const ArtFailure one{std::string(key), fail};
        fail_many({&one, 1}, job);
    }
    std::optional<std::string> winner(std::string_view grp, ArtRole role,
                                      const jobs::Job &job) override;
    void set_winner(std::string_view grp, ArtRole role, std::string_view url,
                    const jobs::Job &job) override;
    void clear_source(std::uint64_t source, const jobs::Job &job) override;

    const std::string &path() const
    {
        return path_;
    }
    bool memory_only() const
    {
        return state_.load(std::memory_order_acquire) == State::memory;
    }
    // Not paused after a full drive or a write error.
    bool writes() const
    {
        return writes_.load(std::memory_order_acquire);
    }
    std::uint64_t cap_bytes() const
    {
        return cap_.load(std::memory_order_relaxed);
    }

  private:
    enum class Sql : std::uint8_t;
    enum class State : std::uint8_t
    {
        closed,
        ready,
        memory,
    };
    class Query;
    // Ready, opening it if need be; takes the lock. False: memory-only for this call.
    bool enter(std::unique_lock<std::mutex> &lock);
    void open_locked();
    bool open_file_locked(bool &corrupt);
    void close_locked();
    // Deletes a damaged file, once a session.
    bool discard_locked();
    Query query(Sql sql);
    // A statement's error: deletes a damaged file, pauses writes or goes memory-only.
    void failed_locked(int code, bool writing);
    void memory_locked(const char *why);
    bool can_write_locked();
    int put_locked(std::string_view key, ArtRole role, const ArtBlob &blob);
    // Deletes the least recently used until `running` is at most `target`, never `keep`.
    int evict_locked(std::uint64_t &running, std::uint64_t target, std::int64_t keep,
                     bool &evicted);
    bool shrink_locked();
    int flush_touched_locked();
    // `work` between BEGIN IMMEDIATE and COMMIT, rolled back on any error.
    int transaction_locked(const std::function<int()> &work);
    void vacuum_locked();

    const std::string directory_, path_;
    const Options options_;
    std::mutex mutex_;
    sqlite3 *db_ = nullptr;
    std::vector<sqlite3_stmt *> statements_;
    std::atomic<State> state_{State::closed};
    std::atomic<bool> writes_{true};
    bool discarded_ = false;
    std::uint64_t paused_until_us_ = 0;
    std::atomic<std::uint64_t> cap_; // lowered by a full drive
    std::uint64_t total_ = 0, fail_rows_ = 0, page_size_ = 4096;
    std::vector<std::pair<std::int64_t, std::int64_t>> touched_; // row id, when
};
} // namespace ptv
