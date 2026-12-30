// ProsperoTV - Persistent programme jobs and bounded recording files.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "iptv_http.h"
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
struct sqlite3;
namespace ptv
{
struct ProgrammeJob
{
    std::int64_t id = 0, source = 0, start = 0, end = 0;
    std::string channel, title, drive;
    bool recording = false;
    int state = 0; // pending, running, completed, failed, cancelled
    std::string result;
};
class ProgrammeJobs
{
  public:
    ~ProgrammeJobs();
    bool open(const std::string &path);
    bool close();
    // From memory: the file is read again only after a write of this object's.
    std::vector<ProgrammeJob> list() const;
    bool save(ProgrammeJob &job);
    bool finish(std::int64_t id, int state, std::string_view result);
    // Pending again: it starts at the next poll if its programme is still on.
    bool restart(std::int64_t id);
    bool remove(std::int64_t id);

  private:
    // False when the read did not go through to the end (BUSY): nothing of it is kept.
    bool read(std::vector<ProgrammeJob> *rows) const;
    sqlite3 *db_ = nullptr;
    mutable std::vector<ProgrammeJob> rows_;
    mutable bool read_ = false;
};
struct RecordingInput
{
    std::string url, user_agent, referrer, authorization, credential_origin, extra_headers;
    std::string portal_url, portal_mac, portal_command;
};
// The stream worker calls the sink in bounded pieces and checks control while waiting.
namespace platform
{
int record_stream(const RecordingInput &, const iptv::http::ListSink &,
                  const iptv::http::RequestControl &, std::string &error);
}
namespace jobs
{
class Scheduler;
}
// One recording at a time, as a recording job: it runs on through playback and the menu's close.
// Nothing here waits for it.
class Recorder
{
  public:
    // Null: a scheduler of its own (tests), which ~Recorder waits for.
    explicit Recorder(jobs::Scheduler *jobs = nullptr);
    ~Recorder();
    Recorder(const Recorder &) = delete;
    Recorder &operator=(const Recorder &) = delete;
    bool start(RecordingInput input, const std::string &drive, std::int64_t end, std::uint64_t now,
               std::int64_t job);
    // Asks it to stop; returns at once.
    void cancel();
    // Started and not taken in by finish().
    bool active() const
    {
        return job_ != nullptr;
    }
    // Its job has ended: finish() takes the result in.
    bool done() const;
    void finish();
    std::uint64_t bytes() const;
    const std::string &result() const
    {
        return result_;
    }
    bool succeeded() const
    {
        return success_;
    }
    struct Job;

  private:
    jobs::Scheduler &jobs();
    jobs::Scheduler *jobs_;
    std::unique_ptr<jobs::Scheduler> own_;
    std::shared_ptr<Job> job_;
    std::string result_;
    std::uint64_t bytes_ = 0;
    bool success_ = false;
};
} // namespace ptv
