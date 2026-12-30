// ProsperoTV - Conservative, bounded background source checks.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "iptv_catalog.h"
#include <atomic>
#include <memory>
#include <string>
#include <vector>
struct sqlite3;
namespace ptv
{
struct PlayRequest;
enum class ProbeOutcome
{
    unknown,
    frame,
    missing,
    unsupported,
    timeout,
    cancelled,
    service
};
struct ProbeResult
{
    ProbeOutcome outcome = ProbeOutcome::unknown;
    int http = 0;
};
// Only channel-entry HTTP 404/410 is definitive; segment errors are inconclusive.
ProbeResult probe_http(int status, bool entry, bool timed_out = false);
ProbeResult combine_probe(ProbeResult prior, ProbeResult next, bool first);
std::uint64_t check_fingerprint(const iptv::ChannelView &channel);
class CheckStore
{
  public:
    // A result for save(), kept until it is written.
    struct Row
    {
        std::string channel;
        std::uint64_t fingerprint = 0;
        ProbeResult result;
        std::uint64_t now = 0;
    };
    ~CheckStore();
    bool open(const std::string &path, std::uint64_t source, unsigned capacity = 250000);
    bool save(std::string_view channel, std::uint64_t fingerprint, ProbeResult result,
              std::uint64_t now);
    bool flush(std::uint64_t now = 0);
    void close();
    static void apply(const std::string &path, iptv::Catalog &catalog, std::uint64_t identity = 0);
    // The two halves of apply(): the rows can be read while another thread has the catalog.
    struct Saved
    {
        std::string channel;
        std::uint64_t fingerprint = 0;
        ProbeOutcome outcome = ProbeOutcome::unknown;
        int http = 0;
        std::uint64_t checked = 0;
    };
    static std::vector<Saved> read(const std::string &path, std::uint64_t identity);
    // How many of them were newer than what the catalog had.
    static unsigned apply(const std::vector<Saved> &rows, iptv::Catalog &catalog);

  private:
    sqlite3 *db_ = nullptr;
    unsigned pending_ = 0, count_ = 0, capacity_ = 250000;
    std::uint64_t flushed_ = 0;
};
namespace jobs
{
class Scheduler;
}
// One channel probe at a time, as a source_check job. Nothing here waits for it.
class SourceCheck
{
  public:
    // Null: a scheduler of its own (tests), which ~SourceCheck waits for.
    explicit SourceCheck(jobs::Scheduler *jobs = nullptr);
    ~SourceCheck();
    SourceCheck(const SourceCheck &) = delete;
    SourceCheck &operator=(const SourceCheck &) = delete;
    // False when one is held, or no thread could be had.
    bool start(const PlayRequest &request);
    // Once its job has ended.
    bool take(ProbeResult &result);
    // Lets it go; it ends on its own thread.
    void stop();
    bool busy() const
    {
        return job_ != nullptr;
    }
    struct Job;

  private:
    jobs::Scheduler &jobs();
    jobs::Scheduler *jobs_;
    std::unique_ptr<jobs::Scheduler> own_;
    std::shared_ptr<Job> job_;
};
} // namespace ptv
